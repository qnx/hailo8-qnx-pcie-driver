// SPDX-License-Identifier: GPL-2.0
/**
 * Copyright (c) 2026 BlackBerry Limited. All rights reserved.
 **/

#include "ep_vdma_control.h"
#include "ep_pcie.h"
#include "qnx/qnx_utils.h"
#include <qnx/qnx_byte_ops.h>
#include <stdlib.h>

/* ====================================================================
 * Forward declarations of private helpers
 * ==================================================================== */
static int allocate_descriptors_list(pci_devhdl_t dev_handle,
    uint32_t descriptors_count, uintptr_t desc_handle,
    bool is_circular, struct hailo_descriptors_list_buffer *descriptors);
static struct hailo_descriptors_list_buffer *
    vdma_get_descriptors_buffer(struct hailo_vdma_context *context,
                                uintptr_t desc_handle);
static int release_descriptor_list(struct hailo_vdma_context *context,
    struct hailo_descriptors_list_buffer *descriptors_buffer);
static void update_interrupts_mask(struct hailo_vdma_controller *ctrl);
static int vdma_buffer_map_impl(struct hailo_vdma_controller *ctrl,
    shm_handle_t shm_handle, uint32_t size,
    enum hailo_dma_data_direction data_direction,
    struct hailo_vdma_buffer *mapped_buffer);
static int vdma_buffer_unmap_impl(struct hailo_vdma_buffer *mapped_buffer);
static struct hailo_vdma_buffer *
    vdma_get_mapped_user_buffer(struct hailo_vdma_context *context,
                                size_t buffer_handle);
static bool is_channel_valid(uint8_t engine_index, uint8_t channel_index);

/* IOCTL handlers */
static int create_descriptor_list_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg);
static int release_descriptor_list_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg);
static int interrupts_enable_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg);
static int interrupts_disable_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg);
static int channel_registers_read_ioctl(struct hailo_vdma_controller *ctrl,
    resmgr_context_t *ctp, io_devctl_t *msg);
static int channel_registers_write_ioctl(struct hailo_vdma_controller *ctrl,
    resmgr_context_t *ctp, io_devctl_t *msg);
static int mark_as_in_use_ioctl(struct hailo_vdma_controller *ctrl,
    resmgr_context_t *ctp, void *current_ocb);
static int interrupts_wait_ioctl(struct hailo_vdma_controller *ctrl,
    resmgr_context_t *ctp, io_devctl_t *msg, iofunc_attr_t *attr);
static int interrupts_read_timestamps_ioctl(struct hailo_vdma_controller *ctrl,
    resmgr_context_t *ctp, io_devctl_t *msg, iofunc_attr_t *attr);
static int vdma_buffer_map_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg);
static int vdma_buffer_unmap_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg);
static int vdma_buffer_sync_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg);
static int desc_list_bind_vdma_buffer_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg);

/* ====================================================================
 * Lifecycle
 * ==================================================================== */

struct hailo_vdma_controller *hailo_vdma_ctrl_create(void)
{
    struct hailo_vdma_controller *ctrl =
        (struct hailo_vdma_controller *)calloc(1, sizeof(*ctrl));
    return ctrl;
}

void hailo_vdma_ctrl_free(struct hailo_vdma_controller *ctrl)
{
    if (ctrl) {
        pthread_cond_destroy(&ctrl->channels_wait_cv);
        pthread_mutex_destroy(&ctrl->channels_wait_mutex);
        free(ctrl);
    }
}

bool hailo_vdma_ctrl_init(struct hailo_vdma_controller *ctrl,
                          pci_bdf_t dev_info,
                          pci_devhdl_t dev_handle,
                          struct hailo_device *device)
{
    struct hailo_resource channel_registers;

    ctrl->dev_info   = dev_info;
    ctrl->dev_handle = dev_handle;
    ctrl->device     = device;
    ctrl->ocb_ptr    = NULL;
    ctrl->smmu_object = NULL;

    channel_registers.address = hailo_device_get_bar(device, BAR2).mapped_address;
    channel_registers.size    = hailo_device_get_bar(device, BAR2).length;
    hailo_vdma_engine_init(&ctrl->engine, &channel_registers);

    memset(&ctrl->interrupts_lock, 0, sizeof(ctrl->interrupts_lock));
    pthread_mutex_init(&ctrl->channels_wait_mutex, NULL);
    pthread_cond_init(&ctrl->channels_wait_cv, NULL);

    return true;
}

/* ====================================================================
 * IOCTL dispatcher
 * ==================================================================== */

int hailo_vdma_ctrl_ioctl_impl(struct hailo_vdma_controller *ctrl,
                                struct hailo_vdma_context *context,
                                resmgr_context_t *ctp,
                                io_devctl_t *msg,
                                iofunc_attr_t *attr)
{
    switch (msg->i.dcmd) {
    case HAILO_VDMA_INTERRUPTS_ENABLE:
        return interrupts_enable_ioctl(ctrl, context, ctp, msg);
    case HAILO_VDMA_INTERRUPTS_DISABLE:
        return interrupts_disable_ioctl(ctrl, context, ctp, msg);
    case HAILO_VDMA_INTERRUPTS_WAIT:
        return interrupts_wait_ioctl(ctrl, ctp, msg, attr);
    case HAILO_VDMA_INTERRUPTS_READ_TIMESTAMPS:
        return interrupts_read_timestamps_ioctl(ctrl, ctp, msg, attr);
    case HAILO_VDMA_BUFFER_MAP:
        return vdma_buffer_map_ioctl(ctrl, context, ctp, msg);
    case HAILO_VDMA_BUFFER_SYNC:
        return vdma_buffer_sync_ioctl(ctrl, context, ctp, msg);
    case HAILO_VDMA_BUFFER_UNMAP:
        return vdma_buffer_unmap_ioctl(ctrl, context, ctp, msg);
    case HAILO_DESC_LIST_CREATE:
        return create_descriptor_list_ioctl(ctrl, context, ctp, msg);
    case HAILO_DESC_LIST_RELEASE:
        return release_descriptor_list_ioctl(ctrl, context, ctp, msg);
    case HAILO_DESC_LIST_BIND_VDMA_BUFFER:
        return desc_list_bind_vdma_buffer_ioctl(ctrl, context, ctp, msg);
    case HAILO_VDMA_CHANNEL_READ_REGISTER:
        return channel_registers_read_ioctl(ctrl, ctp, msg);
    case HAILO_VDMA_CHANNEL_WRITE_REGISTER:
        return channel_registers_write_ioctl(ctrl, ctp, msg);
    case HAILO_MARK_AS_IN_USE:
        return mark_as_in_use_ioctl(ctrl, ctp, context->vdma_context_id);
    default:
        LOGGER__ERROR("Invalid vdma ioctl code 0x%d \n", msg->i.dcmd);
        return -EINVAL;
    }
}

/* ====================================================================
 * Descriptor list allocation
 * ==================================================================== */

static int allocate_descriptors_list(pci_devhdl_t dev_handle,
    uint32_t descriptors_count, uintptr_t desc_handle,
    bool is_circular, struct hailo_descriptors_list_buffer *descriptors)
{
    int err = 0;
    size_t buffer_size;
    size_t aligned_buffer_size;
    const uint64_t align = VDMA_DESCRIPTOR_LIST_ALIGN;
    int fd;
    off_t phys_addr = 0;
    off_t alignment_offset;
    pci_ba_t dma_buf, translated_buff;

    buffer_size = descriptors_count * sizeof(struct hailo_vdma_descriptor);
    buffer_size = ALIGN(buffer_size, align);
    aligned_buffer_size = buffer_size;

    /* Over-allocate by align so we can find a 64KB-aligned region */
    buffer_size = buffer_size + align;

    fd = posix_typed_mem_open(HAILO_POSIX_TYPED_MEMORY_NAME, O_RDWR,
                              POSIX_TYPED_MEM_ALLOCATE_CONTIG);
    if (-1 == fd) {
        err = errno;
        LOGGER__ERROR("Error getting fd from typed memory, errno %d\n", err);
        return -err;
    }

    descriptors->unaligned_driver_address = mmap(NULL, buffer_size,
        PROT_READ | PROT_WRITE | PROT_NOCACHE, MAP_SHARED, fd, 0);

    if (MAP_FAILED == descriptors->unaligned_driver_address) {
        err = errno;
        LOGGER__ERROR("Failed to allocate continuous physical buffer, errno: %d, "
                      "desc_count %u, buffer_size %zu\n",
                      err, descriptors_count, buffer_size);
        close(fd);
        return -err;
    }

    close(fd);

    if (0 != mem_offset(descriptors->unaligned_driver_address, NOFD,
                        buffer_size, &phys_addr, NULL)) {
        int offset_errno = errno;
        LOGGER__ERROR("Failed to get buffer's physical address, errno: %d, "
                      "desc_count %u, buffer_size %zu at virtual address %p\n",
                      offset_errno, descriptors_count, buffer_size,
                      descriptors->unaligned_driver_address);
        if (0 != munmap(descriptors->unaligned_driver_address, buffer_size)) {
            LOGGER__ERROR("failed to free descriptors buffer memory, errno %d, "
                          "at virtual address %p\n",
                          errno, descriptors->unaligned_driver_address);
        }
        return -offset_errno;
    }

    descriptors->physical_address = (dma_addr_t)ALIGN(phys_addr, align);
    alignment_offset = (off_t)(descriptors->physical_address - (uint64_t)phys_addr);
    descriptors->desc_list.desc_list =
        (struct hailo_vdma_descriptor *)((uintptr_t)descriptors->unaligned_driver_address
                                         + alignment_offset);
    descriptors->desc_list.desc_count   = descriptors_count;
    descriptors->desc_list.is_circular  = is_circular;

    dma_buf.addr = descriptors->physical_address;
    dma_buf.size = aligned_buffer_size;
    dma_buf.type = pci_asType_e_MEM;
    dma_buf.attr = (pci_asAttr_e)(pci_asAttr_e_INBOUND | pci_asAttr_e_CONTIG);

    if (PCI_ERR_OK != (err = pci_device_map_as(dev_handle, &dma_buf,
                                                &translated_buff))) {
        LOGGER__ERROR("Failed to translate buffer in allocate descriptors list "
                      "with address %llx, error code %d\n",
                      (unsigned long long)descriptors->physical_address, err);
        return -err;
    }

    descriptors->dma_addr    = translated_buff.addr;
    descriptors->buffer_size = (uint32_t)buffer_size;
    descriptors->handle      = desc_handle;

    return 0;
}

static int create_descriptor_list_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg)
{
    int next_handle;
    int err = -EINVAL;
    struct hailo_desc_list_create_params *create_info =
        (struct hailo_desc_list_create_params *)_DEVCTL_DATA(msg->i);
    struct hailo_descriptors_list_buffer *desc_buf;

    LOGGER__INFO("Create desc list desc_count: %zu\n", create_info->desc_count);

    if (create_info->is_circular && !is_powerof2(create_info->desc_count)) {
        LOGGER__ERROR("Invalid desc count given : %zu, circular descriptors "
                      "list must be power of 2\n", create_info->desc_count);
        return hailo_device_send_status(ctrl->device, ctp, -EINVAL);
    }

    desc_buf = (struct hailo_descriptors_list_buffer *)
                calloc(1, sizeof(*desc_buf));
    if (NULL == desc_buf) {
        LOGGER__ERROR("Failed to allocate buffer for descriptors list struct\n");
        return hailo_device_send_status(ctrl->device, ctp, -ENOMEM);
    }

    next_handle = ++context->last_vdma_handle;

    err = allocate_descriptors_list(ctrl->dev_handle,
        (uint32_t)create_info->desc_count, next_handle,
        create_info->is_circular, desc_buf);
    if (err < 0) {
        LOGGER__ERROR("failed to allocate descriptors buffer\n");
        free(desc_buf);
        return hailo_device_send_status(ctrl->device, ctp, err);
    }

    HAILO_SLIST_PUSH_FRONT(&context->descriptors_buffer_list, desc_buf);

    create_info->dma_address = desc_buf->dma_addr;
    create_info->desc_handle = desc_buf->handle;

    LOGGER__INFO("Created descriptor list, handle 0x%lx\n",
                 (unsigned long)create_info->desc_handle);
    return hailo_device_send_response(ctrl->device, ctp, create_info,
                                      sizeof(*create_info));
}

static int release_descriptor_list_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg)
{
    uintptr_t desc_handle = (*(uintptr_t *)_DEVCTL_DATA(msg->i));
    struct hailo_descriptors_list_buffer *desc_buf;
    int err;

    desc_buf = vdma_get_descriptors_buffer(context, desc_handle);
    if (NULL == desc_buf) {
        LOGGER__ERROR("could not find desc handle %lu\n",
                      (unsigned long)desc_handle);
        return hailo_device_send_status(ctrl->device, ctp, -EINVAL);
    }

    err = release_descriptor_list(context, desc_buf);
    if (0 != err) {
        LOGGER__ERROR("Failed deleting descriptor list, error: %d\n", err);
        return hailo_device_send_status(ctrl->device, ctp, err);
    }

    HAILO_SLIST_REMOVE(&context->descriptors_buffer_list, desc_buf,
                       struct hailo_descriptors_list_buffer);

    LOGGER__INFO("Successfully released descriptor list handle %lu\n",
                 (unsigned long)desc_handle);
    return hailo_device_send_response(ctrl->device, ctp, NULL, 0);
}

static struct hailo_descriptors_list_buffer *
vdma_get_descriptors_buffer(struct hailo_vdma_context *context,
                            uintptr_t desc_handle)
{
    struct hailo_descriptors_list_buffer *n;
    for (n = context->descriptors_buffer_list; n; n = n->next) {
        if (n->handle == desc_handle)
            return n;
    }
    return NULL;
}

/* ====================================================================
 * Context init / destroy
 * ==================================================================== */

void hailo_vdma_ctrl_context_init(struct hailo_vdma_context *ctx,
                                  void *vdma_context_id)
{
    ctx->last_vdma_user_buffer_handle = 0;
    ctx->last_vdma_handle             = 0;
    ctx->mapped_user_buffer_list      = NULL;
    ctx->descriptors_buffer_list      = NULL;
    ctx->vdma_context_id              = vdma_context_id;
    ctx->next                         = NULL;
}

void hailo_vdma_ctrl_context_destroy(struct hailo_vdma_controller *ctrl,
                                     struct hailo_vdma_context *ctx)
{
    struct hailo_descriptors_list_buffer *dl, *dl_next;
    int err;

    if (ctrl->ocb_ptr == ctx->vdma_context_id) {
        const uint32_t ALL_CHANNELS = 0xFFFFFFFF;
        hailo_vdma_engine_disable_channel_interrupts(&ctrl->engine,
                                                     ALL_CHANNELS);

        ThreadCtl(_NTO_TCTL_IO, 0);
        InterruptLock(&ctrl->interrupts_lock);
        hailo_vdma_engine_clear_channel_interrupts(&ctrl->engine, ALL_CHANNELS);
        InterruptUnlock(&ctrl->interrupts_lock);

        update_interrupts_mask(ctrl);

        err = hailo_vdma_engine_stop_all_channels(&ctrl->engine);
        if (err < 0) {
            LOGGER__ERROR("Failed stopping vdma channels, error %d\n", err);
        }
    }

    /* Free all descriptor lists */
    for (dl = ctx->descriptors_buffer_list; dl; dl = dl_next) {
        dl_next = dl->next;
        if (0 != (err = release_descriptor_list(ctx, dl))) {
            LOGGER__ERROR("failed to release descriptors list, errno %d\n", err);
        }
    }
    ctx->descriptors_buffer_list = NULL;

    if (ctrl->ocb_ptr == ctx->vdma_context_id) {
        ctrl->ocb_ptr = NULL;
    }
}

static int release_descriptor_list(struct hailo_vdma_context *context,
    struct hailo_descriptors_list_buffer *desc_buf)
{
    int err = 0;
    (void)context;

    if (0 != munmap(desc_buf->unaligned_driver_address, desc_buf->buffer_size)) {
        err = errno;
        LOGGER__ERROR("failed to free descriptors buffer, errno %d, "
                      "handle 0x%lx\n", err, (unsigned long)desc_buf->handle);
    }

    free(desc_buf);
    return -err;
}

/* ====================================================================
 * Interrupt mask update
 * ==================================================================== */

static void update_interrupts_mask(struct hailo_vdma_controller *ctrl)
{
    hailo_pcie_update_channel_interrupts_mask(
        hailo_device_get_pcie_resources(ctrl->device),
        ctrl->engine.enabled_channels);
}

/* ====================================================================
 * Interrupt enable / disable / wait / timestamps
 * ==================================================================== */

static int interrupts_enable_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg)
{
    uint32_t channels_bitmap;
    struct hailo_vdma_interrupts_enable_params *input =
        (struct hailo_vdma_interrupts_enable_params *)_DEVCTL_DATA(msg->i);

    (void)context;
    LOGGER__INFO("HAILO_VDMA_INTERRUPTS_ENABLE\n");

    channels_bitmap = input->channels_bitmap_per_engine[0];
    if (0 != (channels_bitmap & ctrl->engine.enabled_channels)) {
        LOGGER__ERROR("Trying to enable channels (0x%x) that are already "
                      "enabled (0x%x)\n",
                      channels_bitmap, ctrl->engine.enabled_channels);
        return hailo_device_send_status(ctrl->device, ctp, -EINVAL);
    }

    hailo_vdma_engine_enable_channel_interrupts(&ctrl->engine, channels_bitmap,
                                                input->enable_timestamps_measure);
    update_interrupts_mask(ctrl);

    LOGGER__INFO("HAILO_VDMA_INTERRUPTS_ENABLE enabled bitmap 0x%x\n",
                 channels_bitmap);
    return hailo_device_send_response(ctrl->device, ctp, NULL, 0);
}

static int interrupts_disable_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg)
{
    uint32_t channels_bitmap;
    struct hailo_vdma_interrupts_disable_params *input =
        (struct hailo_vdma_interrupts_disable_params *)_DEVCTL_DATA(msg->i);

    (void)context;
    LOGGER__INFO("HAILO_VDMA_INTERRUPTS_DISABLE\n");

    channels_bitmap = input->channels_bitmap_per_engine[0];
    if (channels_bitmap != (channels_bitmap & ctrl->engine.enabled_channels)) {
        LOGGER__ERROR("Trying to disable channels (0x%x) not enabled (0x%x)\n",
                      channels_bitmap, ctrl->engine.enabled_channels);
        return hailo_device_send_status(ctrl->device, ctp, -EINVAL);
    }

    hailo_vdma_engine_disable_channel_interrupts(&ctrl->engine, channels_bitmap);
    update_interrupts_mask(ctrl);

    pthread_mutex_lock(&ctrl->channels_wait_mutex);

    ThreadCtl(_NTO_TCTL_IO, 0);
    InterruptLock(&ctrl->interrupts_lock);
    hailo_vdma_engine_clear_channel_interrupts(&ctrl->engine, channels_bitmap);
    InterruptUnlock(&ctrl->interrupts_lock);

    pthread_mutex_unlock(&ctrl->channels_wait_mutex);

    pthread_cond_broadcast(&ctrl->channels_wait_cv);

    LOGGER__INFO("HAILO_VDMA_INTERRUPTS_DISABLE disabled bitmap 0x%x\n",
                 channels_bitmap);
    return hailo_device_send_response(ctrl->device, ctp, NULL, 0);
}

static int channel_registers_read_ioctl(struct hailo_vdma_controller *ctrl,
    resmgr_context_t *ctp, io_devctl_t *msg)
{
    struct hailo_vdma_channel_read_register_params *params =
        (struct hailo_vdma_channel_read_register_params *)_DEVCTL_DATA(msg->i);
    int err;

    if (params->engine_index >= HAILO_PCIE_DMA_ENGINES_COUNT) {
        LOGGER__ERROR("Invalid engine index %u\n", params->engine_index);
        return hailo_device_send_status(ctrl->device, ctp, -EINVAL);
    }

    err = hailo_vdma_channel_read_register(params,
                                           &ctrl->engine.channel_registers);
    if (0 != err) {
        LOGGER__ERROR("hailo vdma channel registers read failed %d\n", err);
        return hailo_device_send_status(ctrl->device, ctp, err);
    }

    return hailo_device_send_response(ctrl->device, ctp, params, sizeof(*params));
}

static int channel_registers_write_ioctl(struct hailo_vdma_controller *ctrl,
    resmgr_context_t *ctp, io_devctl_t *msg)
{
    struct hailo_vdma_channel_write_register_params *params =
        (struct hailo_vdma_channel_write_register_params *)_DEVCTL_DATA(msg->i);
    int err;

    if (params->engine_index >= HAILO_PCIE_DMA_ENGINES_COUNT) {
        LOGGER__ERROR("Invalid engine index %u\n", params->engine_index);
        return hailo_device_send_status(ctrl->device, ctp, -EINVAL);
    }

    err = hailo_vdma_channel_write_register(params,
                                            &ctrl->engine.channel_registers);
    if (0 != err) {
        LOGGER__ERROR("hailo vdma channel registers write failed %d\n", err);
        return hailo_device_send_status(ctrl->device, ctp, err);
    }

    return hailo_device_send_response(ctrl->device, ctp, NULL, 0);
}

static int mark_as_in_use_ioctl(struct hailo_vdma_controller *ctrl,
    resmgr_context_t *ctp, void *current_ocb)
{
    struct hailo_mark_as_in_use_params params = {0};

    if (current_ocb == ctrl->ocb_ptr) {
        params.in_use = false;
    } else if (NULL != ctrl->ocb_ptr) {
        params.in_use = true;
    } else {
        ctrl->ocb_ptr = current_ocb;
        params.in_use = false;
    }

    return hailo_device_send_response(ctrl->device, ctp, &params,
                                      sizeof(params));
}

static int interrupts_wait_ioctl(struct hailo_vdma_controller *ctrl,
    resmgr_context_t *ctp, io_devctl_t *msg, iofunc_attr_t *attr)
{
    int err = 0;
    struct hailo_vdma_interrupts_wait_params intr_args;
    uint32_t channels_bitmap;
    uint32_t irq_channels_bitmap;
    const uint8_t engine_index = 0;

    if (sizeof(intr_args) != resmgr_msgread(ctp, &intr_args, sizeof(intr_args),
                                            sizeof(msg->i))) {
        err = errno;
        LOGGER__ERROR("Error reading interrupt wait message, errno: %d\n", err);
        return hailo_device_send_status(ctrl->device, ctp, -err);
    }

    channels_bitmap = intr_args.channels_bitmap_per_engine[0];
    if (0 == channels_bitmap) {
        LOGGER__ERROR("Got an empty bitmap for wait interrupts\n");
        return hailo_device_send_status(ctrl->device, ctp, -EINVAL);
    }

    /* Release general ioctl mutex + iofunc attr so other threads aren't blocked */
    pthread_mutex_unlock(hailo_device_get_general_mutex(ctrl->device));

    if (EOK != (err = iofunc_attr_unlock(attr))) {
        LOGGER__ERROR("Error unlocking iofunc attributes, error %d\n", err);
        return err;
    }

    /* Wait for interrupt */
    pthread_mutex_lock(&ctrl->channels_wait_mutex);
    while (!hailo_vdma_engine_got_interrupt(&ctrl->engine, channels_bitmap)) {
        pthread_cond_wait(&ctrl->channels_wait_cv, &ctrl->channels_wait_mutex);
    }
    pthread_mutex_unlock(&ctrl->channels_wait_mutex);

    /* Relock */
    if (EOK != (err = iofunc_attr_lock(attr))) {
        LOGGER__ERROR("Error locking iofunc attributes, error %d\n", err);
        return err;
    }

    pthread_mutex_lock(hailo_device_get_general_mutex(ctrl->device));

    /* Read interrupt data */
    ThreadCtl(_NTO_TCTL_IO, 0);
    InterruptLock(&ctrl->interrupts_lock);
    irq_channels_bitmap = hailo_vdma_engine_read_interrupts(&ctrl->engine,
                                                            channels_bitmap);
    InterruptUnlock(&ctrl->interrupts_lock);

    intr_args.channels_count = 0;
    err = hailo_vdma_engine_fill_irq_data(&intr_args, &ctrl->engine,
                                          engine_index, irq_channels_bitmap);
    if (err < 0) {
        LOGGER__ERROR("Failed read irq data for bitmap 0x%x, err %d\n",
                      channels_bitmap, err);
        return hailo_device_send_status(ctrl->device, ctp, err);
    }

    return hailo_device_send_response(ctrl->device, ctp, &intr_args,
                                      sizeof(intr_args));
}

static int interrupts_read_timestamps_ioctl(struct hailo_vdma_controller *ctrl,
    resmgr_context_t *ctp, io_devctl_t *msg, iofunc_attr_t *attr)
{
    int err = 0;
    struct hailo_vdma_interrupts_read_timestamp_params params;
    (void)attr;

    if (sizeof(params) != resmgr_msgread(ctp, &params, sizeof(params),
                                         sizeof(msg->i))) {
        err = errno;
        LOGGER__ERROR("Error reading timestamp message, errno: %d\n", err);
        return hailo_device_send_status(ctrl->device, ctp, -err);
    }

    if (params.engine_index >= HAILO_PCIE_DMA_ENGINES_COUNT) {
        LOGGER__ERROR("Invalid engine index %u\n", params.engine_index);
        return hailo_device_send_status(ctrl->device, ctp, -EINVAL);
    }

    err = hailo_vdma_engine_read_timestamps(&ctrl->engine, &params);
    if (err < 0) {
        LOGGER__ERROR("Error reading interrupt timestamps %u:%u errno: %d\n",
                      params.engine_index, params.channel_index, err);
        return hailo_device_send_status(ctrl->device, ctp, err);
    }

    return hailo_device_send_array_response(ctrl->device, ctp, sizeof(params),
                                            &params);
}

/* ====================================================================
 * IRQ handler (called from ISR thread context)
 * ==================================================================== */

void hailo_vdma_ctrl_irq_handler(struct hailo_vdma_controller *ctrl,
                                 uint32_t channels_bitmap)
{
    pthread_mutex_lock(&ctrl->channels_wait_mutex);
    hailo_vdma_engine_push_timestamps(&ctrl->engine, channels_bitmap);

    InterruptLock(&ctrl->interrupts_lock);
    hailo_vdma_engine_set_channel_interrupts(&ctrl->engine, channels_bitmap);
    InterruptUnlock(&ctrl->interrupts_lock);

    pthread_mutex_unlock(&ctrl->channels_wait_mutex);

    pthread_cond_broadcast(&ctrl->channels_wait_cv);
}

/* ====================================================================
 * Buffer map / unmap
 * ==================================================================== */

static int vdma_buffer_map_impl(struct hailo_vdma_controller *ctrl,
    shm_handle_t shm_handle, uint32_t size,
    enum hailo_dma_data_direction data_direction,
    struct hailo_vdma_buffer *mapped_buffer)
{
    int err = 0;
    void *virtual_address;
    struct sg_table *sg_table;
    uint32_t PAGE_SIZE_VAL;
    uint32_t num_pages;
    uint32_t index = 0;
    uint32_t acc_size = 0;

    virtual_address = mmap_handle(NULL, size,
        PROT_READ | PROT_WRITE | PROT_NOCACHE, MAP_SHARED, shm_handle, 0);
    if (MAP_FAILED == virtual_address) {
        err = errno;
        LOGGER__ERROR("Failed to map shared memory, error: %d\n", err);
        return -err;
    }

    sg_table = &mapped_buffer->sg_table;
    PAGE_SIZE_VAL = (uint32_t)sysconf(_SC_PAGESIZE);
    num_pages = (size + PAGE_SIZE_VAL - 1) / PAGE_SIZE_VAL;

    sg_table->sgl = (struct scatterlist *)malloc(num_pages *
                                                  sizeof(struct scatterlist));
    if (NULL == sg_table->sgl) {
        LOGGER__ERROR("Failed to allocate scatterlists\n");
        munmap(virtual_address, size);
        return -ENOMEM;
    }

    while ((index < num_pages) && (acc_size < size)) {
        off_t offset = 0;
        size_t len_continuous = 0;
        pci_ba_t dma_buf, translated_buff;

        err = mem_offset((void *)((uintptr_t)virtual_address + acc_size),
                         NOFD, size, &offset, &len_continuous);
        if (0 != err) {
            LOGGER__ERROR("Error getting physical address\n");
            free(sg_table->sgl);
            munmap(virtual_address, size);
            return -EINVAL;
        }

        dma_buf.addr = (pci_ba_val_t)offset;
        dma_buf.size = len_continuous;
        dma_buf.type = pci_asType_e_MEM;
        dma_buf.attr = (pci_asAttr_e)(pci_asAttr_e_INBOUND | pci_asAttr_e_CONTIG);

        if (PCI_ERR_OK != (err = pci_device_map_as(ctrl->dev_handle, &dma_buf,
                                                    &translated_buff))) {
            LOGGER__ERROR("Failed to translate buffer at %llx, error %d\n",
                          (unsigned long long)offset, err);
            free(sg_table->sgl);
            munmap(virtual_address, size);
            return -err;
        }

        sg_table->sgl[index].dma_address = translated_buff.addr;
        sg_table->sgl[index].length      = (unsigned int)len_continuous;

        LOGGER__INFO("SG index: %u dma_addr: 0x%llx length %zu\n",
                     index, (unsigned long long)translated_buff.addr,
                     len_continuous);

        acc_size += (uint32_t)len_continuous;
        index++;
    }

    if (size != acc_size) {
        LOGGER__ERROR("SG accumulated size %u != buffer size %u\n",
                      acc_size, size);
        free(sg_table->sgl);
        munmap(virtual_address, size);
        return -ENOMEM;
    }

    sg_table->nents = index;
    mapped_buffer->driver_virtual_address = virtual_address;
    mapped_buffer->size           = size;
    mapped_buffer->data_direction = data_direction;

    return 0;
}

static int vdma_buffer_map_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg)
{
    struct hailo_vdma_buffer_map_params *buf_info =
        (struct hailo_vdma_buffer_map_params *)_DEVCTL_DATA(msg->i);
    struct hailo_vdma_buffer *mapped_buffer;
    int err;

    if (!((HAILO_DMA_FROM_DEVICE == buf_info->data_direction) ||
          (HAILO_DMA_TO_DEVICE == buf_info->data_direction) ||
          (HAILO_DMA_BIDIRECTIONAL == buf_info->data_direction))) {
        LOGGER__ERROR("Error Invalid dma data direction %d\n",
                      buf_info->data_direction);
        return hailo_device_send_status(ctrl->device, ctp, -EINVAL);
    }

    LOGGER__INFO("shared memory handle %d size: %zu\n",
                 buf_info->shared_memory_handle, buf_info->size);

    mapped_buffer = (struct hailo_vdma_buffer *)calloc(1, sizeof(*mapped_buffer));
    if (NULL == mapped_buffer) {
        LOGGER__ERROR("Failed to allocate buffer for vdma buffer struct\n");
        return hailo_device_send_status(ctrl->device, ctp, -ENOMEM);
    }

    err = vdma_buffer_map_impl(ctrl, buf_info->shared_memory_handle,
                               (uint32_t)buf_info->size,
                               buf_info->data_direction, mapped_buffer);
    if (err < 0) {
        free(mapped_buffer);
        LOGGER__ERROR("failed map buffer handle %ld, error: %d\n",
                      (long)buf_info->shared_memory_handle, err);
        return hailo_device_send_status(ctrl->device, ctp, err);
    }

    mapped_buffer->handle               = context->last_vdma_user_buffer_handle++;
    mapped_buffer->shared_memory_handle = buf_info->shared_memory_handle;

    HAILO_SLIST_PUSH_FRONT(&context->mapped_user_buffer_list, mapped_buffer);
    buf_info->mapped_handle = mapped_buffer->handle;

    LOGGER__INFO("buffer shm handle %ld (handle %zu) is mapped\n",
                 (long)buf_info->shared_memory_handle, buf_info->mapped_handle);
    return hailo_device_send_response(ctrl->device, ctp, buf_info,
                                      sizeof(*buf_info));
}

static struct hailo_vdma_buffer *
vdma_get_mapped_user_buffer(struct hailo_vdma_context *context,
                            size_t buffer_handle)
{
    struct hailo_vdma_buffer *n;
    for (n = context->mapped_user_buffer_list; n; n = n->next) {
        if (n->handle == buffer_handle)
            return n;
    }
    return NULL;
}

static bool is_channel_valid(uint8_t engine_index, uint8_t channel_index)
{
    return (engine_index < HAILO_PCIE_DMA_ENGINES_COUNT) &&
           (channel_index < MAX_VDMA_CHANNELS_PER_ENGINE);
}

static int vdma_buffer_unmap_impl(struct hailo_vdma_buffer *mapped_buffer)
{
    int err = 0;
    if (0 != munmap(mapped_buffer->driver_virtual_address,
                    mapped_buffer->size)) {
        err = errno;
        LOGGER__ERROR("Error unmapping vdma buffer memory, Error %d\n", err);
    }
    free(mapped_buffer->sg_table.sgl);
    return -err;
}

static int vdma_buffer_sync_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg)
{
    /*
    struct hailo_vdma_buffer_sync_params *sync_info =
        (struct hailo_vdma_buffer_sync_params *)_DEVCTL_DATA(msg->i);
    struct hailo_vdma_buffer *mapped_buffer;
    int err;

    LOGGER__INFO("buffer sync handle %zu\n", sync_info->mapped_handle);

    mapped_buffer = vdma_get_mapped_user_buffer(context, sync_info->mapped_handle);
    if (NULL == mapped_buffer) {
        LOGGER__ERROR("buffer handle %zu not found\n", sync_info->mapped_handle);
        return hailo_device_send_status(ctrl->device, ctp, -EINVAL);
    }

    err = hailo_pcie_dma_sync_for_cpu(ctrl->device, &mapped_buffer->sg_table,
                                      mapped_buffer->data_direction);
    if (err < 0) {
        LOGGER__ERROR("Error syncing buffer for CPU, error: %d\n", err);
        return hailo_device_send_status(ctrl->device, ctp, err);
    }

    return hailo_device_send_response(ctrl->device, ctp, NULL, 0);
    */
    LOGGER__INFO("vdma_buffer_sync_ioctl is not implemented in QNX\n");
    return hailo_device_send_status(ctrl->device, ctp, 0);
}

static int vdma_buffer_unmap_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg)
{
    struct hailo_vdma_buffer_unmap_params *buf_info =
        (struct hailo_vdma_buffer_unmap_params *)_DEVCTL_DATA(msg->i);
    struct hailo_vdma_buffer *mapped_buffer;
    int err;

    LOGGER__INFO("unmap user buffer handle %zu\n", buf_info->mapped_handle);

    mapped_buffer = vdma_get_mapped_user_buffer(context, buf_info->mapped_handle);
    if (NULL == mapped_buffer) {
        LOGGER__ERROR("buffer handle %zu not found\n", buf_info->mapped_handle);
        return hailo_device_send_status(ctrl->device, ctp, -EINVAL);
    }

    HAILO_SLIST_REMOVE(&context->mapped_user_buffer_list, mapped_buffer,
                       struct hailo_vdma_buffer);

    err = vdma_buffer_unmap_impl(mapped_buffer);
    if (0 != err) {
        LOGGER__ERROR("Error unmapping buffer, error: %d\n", err);
    }

    free(mapped_buffer);
    return hailo_device_send_response(ctrl->device, ctp, NULL, 0);
}

static int desc_list_bind_vdma_buffer_ioctl(struct hailo_vdma_controller *ctrl,
    struct hailo_vdma_context *context, resmgr_context_t *ctp, io_devctl_t *msg)
{
    struct hailo_desc_list_bind_vdma_buffer_params *configure_info =
        (struct hailo_desc_list_bind_vdma_buffer_params *)_DEVCTL_DATA(msg->i);
    struct hailo_vdma_buffer *mapped_buffer;
    struct hailo_descriptors_list_buffer *desc_buf;
    int res;

    LOGGER__INFO("desc list bind: buffer_handle=%zu desc_handle=%llu "
                 "starting_desc=%u\n",
                 configure_info->buffer_handle,
                 (unsigned long long)configure_info->desc_handle,
                 configure_info->starting_desc);

    mapped_buffer = vdma_get_mapped_user_buffer(context,
                                                configure_info->buffer_handle);
    if (NULL == mapped_buffer) {
        LOGGER__ERROR("Could not find mapped buffer handle: %zu\n",
                      configure_info->buffer_handle);
        return hailo_device_send_status(ctrl->device, ctp, -EFAULT);
    }

    desc_buf = vdma_get_descriptors_buffer(context,
                                           configure_info->desc_handle);
    if (NULL == desc_buf) {
        LOGGER__ERROR("Could not find descriptor list handle: %llu\n",
                      (unsigned long long)configure_info->desc_handle);
        return hailo_device_send_status(ctrl->device, ctp, -EFAULT);
    }

    res = hailo_vdma_program_descriptors_list(
        configure_info,
        &desc_buf->desc_list,
        &mapped_buffer->sg_table,
        hailo_pcie_encode_dma_address,
        HAILO_PCIE_HOST_DMA_DATA_ID);
    if (res < 0) {
        LOGGER__ERROR("hailo_vdma_program_descriptors_list failed %d\n", res);
        return hailo_device_send_status(ctrl->device, ctp, res);
    }

    LOGGER__INFO("Successfully bound desc list: buffer_handle=%zu "
                 "desc_handle=%llu\n",
                 configure_info->buffer_handle,
                 (unsigned long long)configure_info->desc_handle);
    return hailo_device_send_response(ctrl->device, ctp, NULL, 0);
}

/* ====================================================================
 * Desc list mmap
 * ==================================================================== */

int hailo_vdma_ctrl_desc_list_mmap(struct hailo_vdma_controller *ctrl,
                                   struct hailo_vdma_context *context,
                                   resmgr_context_t *ctp,
                                   io_devctl_t *msg)
{
    struct hailo_non_linux_desc_list_mmap_params *mmap_params =
        (struct hailo_non_linux_desc_list_mmap_params *)_DEVCTL_DATA(msg->i);
    struct hailo_descriptors_list_buffer *desc_buf;

    LOGGER__INFO("Map vdma_handle %llu\n",
                 (unsigned long long)mmap_params->desc_handle);

    desc_buf = vdma_get_descriptors_buffer(context, mmap_params->desc_handle);
    if (NULL == desc_buf) {
        LOGGER__ERROR("Could not find handle %llu to mmap\n",
                      (unsigned long long)mmap_params->desc_handle);
        return hailo_device_send_status(ctrl->device, ctp, -EINVAL);
    }

    if (mmap_params->size > desc_buf->buffer_size) {
        LOGGER__ERROR("Requested size %zu > descriptor list size %u\n",
                      mmap_params->size, desc_buf->buffer_size);
        return hailo_device_send_status(ctrl->device, ctp, -EINVAL);
    }

    mmap_params->user_address = (void *)desc_buf->physical_address;
    return hailo_device_send_response(ctrl->device, ctp, mmap_params,
                                      sizeof(*mmap_params));
}

// SPDX-License-Identifier: GPL-2.0
/**
 * Copyright (c) 2026 BlackBerry Limited. All rights reserved.
 **/

#include "nnc.h"
#include "pcie/ep_pcie.h"
#include "common/hailo_devctl_common.h"
#include "pcie/ep_infra.h"
#include "common/hailo_hrt_version.h"
#include "pcie/ep_vdma_control.h"
#include "qnx/qnx_utils.h"
#include <devctl.h>
#include <assert.h>
#include <sched.h>

/* ====================================================================
 * Module-level state
 * ==================================================================== */
static resmgr_connect_funcs_t   s_connect_funcs;
static resmgr_io_funcs_t        s_io_funcs;
static struct hailo_iofunc_attr s_attr;

/* Scheduler policy for high-priority ISR thread */
#ifndef SCHED_HIGH_PRIORITY_IST
#define SCHED_HIGH_PRIORITY_IST SCHED_FIFO
#endif

/* ====================================================================
 * Forward declarations of private helpers
 * ==================================================================== */
static bool     hailo_check_bar_readability(struct hailo_device *dev);
static pci_cap_t hailo_enable_capability(struct hailo_device *dev, pci_capid_t cap_id);
static bool     hailo_disable_capability(struct hailo_device *dev, pci_capid_t cap_id);
static int      hailo_get_desc_page_size(struct hailo_device *dev,
                    uint32_t *out_page_size, uint32_t force_desc_page_size);
static int      hailo_enable_interrupts(struct hailo_device *dev);
static int      load_firmware(struct hailo_device *dev);
static int      load_firmware_config(struct hailo_device *dev,
                    const struct hailo_config_constants *config);
static int      write_firmware(struct hailo_device *dev, const char *filename);
static int      cleanup_resource_manager(struct hailo_device *dev);
static int      fw_control(struct hailo_device *dev, struct hailo_fw_control *command);
static void     irq_handler(struct hailo_device *dev);
static const struct sigevent *hailo_isr_handler(void *arg, int id);
static void    *hailo_interrupts_thread(void *arg);

/* IOCTL sub-handlers */
static int general_ioctl_impl(struct hailo_device *dev, resmgr_context_t *ctp,
                              io_devctl_t *msg, iofunc_ocb_t *ocb);
static int hailo_query_driver_info(struct hailo_device *dev, resmgr_context_t *ctp);
static int hailo_query_device_properties(struct hailo_device *dev, resmgr_context_t *ctp);
static int memory_transfer(struct hailo_device *dev, resmgr_context_t *ctp,
                           io_devctl_t *msg);
static int hailo_fw_control_ioctl(struct hailo_device *dev, resmgr_context_t *ctp,
                                  io_devctl_t *msg);
static int read_log(struct hailo_device *dev, resmgr_context_t *ctp, io_devctl_t *msg);
static int add_notification_wait(struct hailo_device *dev, void *context_id);
static int get_notification_wait_thread(struct hailo_device *dev, void *context_id,
                struct hailo_notification_wait **out);
static int disable_notification(struct hailo_device *dev, resmgr_context_t *ctp,
                                void *context_id);
static void firmware_notification_irq_handler(struct hailo_device *dev);
static int read_notification(struct hailo_device *dev, resmgr_context_t *ctp,
                             void *context_id);
static void clear_notification_wait_list(struct hailo_device *dev, void *context_id);
static int add_vdma_context(struct hailo_device *dev, void *vdma_context_id);
static struct hailo_vdma_context *find_vdma_context(struct hailo_device *dev,
                                                    void *vdma_context_id);
static int release_vdma_context(struct hailo_device *dev, void *vdma_context_id);

/* ====================================================================
 * hailo_device lifecycle
 * ==================================================================== */

void hailo_device_init(struct hailo_device *dev)
{
    memset(dev, 0, sizeof(*dev));
    dev->pci_bdf                = 0;
    dev->dev_handle             = NULL;
    dev->pci_irq                = (pci_irq_t)-1;
    dev->interrupts_enabled     = false;
    dev->resources_initialized  = false;
    dev->resource_manager_id    = INVALID_RESOURCE_MANAGER_HANDLE;
    dev->resource_manager_dpp   = NULL;
    dev->resource_manager_tpp   = NULL;
    dev->isr_thread             = (pthread_t)-1;
    dev->isr_thread_running     = false;
    dev->vdma_controller        = NULL;
    dev->notification_wait_list = NULL;
    dev->vdma_contexts_list     = NULL;

    pthread_mutex_init(&dev->fw_control_mutex, NULL);
    hailo_completion_init(&dev->fw_control_completion);
    pthread_mutex_init(&dev->ioctl_mutex, NULL);
    memset(&dev->notification_spinlock, 0, sizeof(dev->notification_spinlock));
    memset(&dev->notification_wait_list_spinlock, 0,
           sizeof(dev->notification_wait_list_spinlock));
}

void hailo_device_destroy(struct hailo_device *dev)
{
    int err = 0;
    size_t i;

    LOGGER__INFO("Remove: Releasing board\n");

    if (0 != (err = cleanup_resource_manager(dev))) {
        LOGGER__ERROR("Error destroying resource manager, error: %d\n", err);
    }

    if (dev->interrupts_enabled) {
        dev->isr_thread_running = false;
        if ((pthread_t)-1 != dev->isr_thread) {
            if (EOK != (err = pthread_join(dev->isr_thread, NULL))) {
                LOGGER__ERROR("ERROR joining ISR thread, errno: %d\n", err);
            }
        }

        if (!hailo_disable_capability(dev, MSI_CAP_ID)) {
            LOGGER__ERROR("ERROR Disabling MSI capability\n");
        }

        hailo_pcie_disable_interrupts(&dev->pcie_resources);
    }

    if (dev->resources_initialized) {
        for (i = 0; i < MAX_BAR; i++) {
            if (-1 == munmap_device_memory((void *)dev->bars[i].mapped_address,
                                           dev->bars[i].length)) {
                LOGGER__ERROR("ERROR unmapping BAR memory\n");
            }
        }
    }

    if (NULL != dev->dev_handle) {
        if (PCI_ERR_OK != pci_device_detach(dev->dev_handle)) {
            LOGGER__ERROR("ERROR detaching handle\n");
        }
    }

    if (dev->vdma_controller) {
        hailo_vdma_ctrl_free(dev->vdma_controller);
        dev->vdma_controller = NULL;
    }

    hailo_completion_destroy(&dev->fw_control_completion);
    pthread_mutex_destroy(&dev->fw_control_mutex);
    pthread_mutex_destroy(&dev->ioctl_mutex);

    LOGGER__INFO("Remove: successfully released device\n");
}

/* ====================================================================
 * Probe / init
 * ==================================================================== */

bool hailo_device_probe(struct hailo_device *dev)
{
    pci_err_t pci_err_code;
    int num_bars = MAX_BAR;
    pci_ba_t bars[MAX_BAR];
    uintptr_t mapped_addresses[MAX_BAR];
    size_t i;
    uint32_t desc_page_size = 0;
    int err;

    dev->pci_bdf = pci_device_find(0, PCI_VENDOR_ID_HAILO,
                                   PCI_DEVICE_ID_HAILO_HAILO8, PCI_CCODE_ANY);
    if (PCI_BDF_NONE == dev->pci_bdf) {
        LOGGER__ERROR("Error, could not find Hailo device\n");
        return false;
    }

    dev->dev_handle = pci_device_attach(dev->pci_bdf,
                                        pci_attachFlags_e_EXCLUSIVE,
                                        &pci_err_code);
    if (NULL == dev->dev_handle) {
        LOGGER__ERROR("Error attaching to Hailo PCIe device, error: %d\n",
                      pci_err_code);
        return false;
    }

    LOGGER__INFO("Probing on: %04x:%04x...\n", PCI_VENDOR_ID_HAILO,
                 PCI_DEVICE_ID_HAILO_HAILO8);

    pci_err_code = pci_device_read_ba(dev->dev_handle, &num_bars, bars,
                                      pci_reqType_e_UNSPECIFIED);
    if (PCI_ERR_OK != pci_err_code) {
        LOGGER__ERROR("Error reading PCIe BARs, error: %d\n", pci_err_code);
        return false;
    }

    for (i = 0; i < MAX_BAR; i++) {
        mapped_addresses[i] = (uintptr_t)mmap_device_memory(
            NULL, bars[i].size,
            PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, bars[i].addr);

        if (mapped_addresses[i] == (uintptr_t)MAP_FAILED) {
            LOGGER__ERROR("Error mapping BAR %zu, errno: %d\n", i, errno);
            return false;
        }

        dev->bars[i].phys_address   = bars[i].addr;
        dev->bars[i].mapped_address = mapped_addresses[i];
        dev->bars[i].length         = bars[i].size;

        LOGGER__INFO("BAR %d: mapped=0x%08x%08x phys=0x%08x%08x len=%llu\n",
            bars[i].bar_num,
            (uint32_t)(((uint64_t)mapped_addresses[i] >> 32) & 0xFFFFFFFF),
            (uint32_t)((uint64_t)mapped_addresses[i] & 0xFFFFFFFF),
            (uint32_t)(((uint64_t)bars[i].addr >> 32) & 0xFFFFFFFF),
            (uint32_t)((uint64_t)bars[i].addr & 0xFFFFFFFF),
            (unsigned long long)bars[i].size);
    }

    dev->pcie_resources.config.address          = dev->bars[BAR0].mapped_address;
    dev->pcie_resources.config.size             = dev->bars[BAR0].length;
    dev->pcie_resources.vdma_registers.address  = dev->bars[BAR2].mapped_address;
    dev->pcie_resources.vdma_registers.size     = dev->bars[BAR2].length;
    dev->pcie_resources.fw_access.address       = dev->bars[BAR4].mapped_address;
    dev->pcie_resources.fw_access.size          = dev->bars[BAR4].length;

    /* TODO: HRT-6139 - Add support for Hailo15 */
    dev->pcie_resources.board_type = HAILO_BOARD_TYPE_HAILO8;

    dev->resources_initialized = true;

    if (!hailo_check_bar_readability(dev)) {
        LOGGER__ERROR("failed reading from BAR0 sanity check\n");
        return false;
    }

    if (0 != hailo_get_desc_page_size(dev, &desc_page_size, 0)) {
        LOGGER__ERROR("failed getting PCIe descriptor page size\n");
        return false;
    }
    dev->desc_page_size = desc_page_size;

    err = hailo_enable_interrupts(dev);
    if (err < 0) {
        LOGGER__ERROR("failed Enabling Interrupts, error: %d\n", err);
        return false;
    }
    dev->interrupts_enabled = true;

    if (0 != (err = load_firmware(dev))) {
        LOGGER__ERROR("failed Loading Firmware, error: %d\n", err);
        return false;
    }

    dev->vdma_controller = hailo_vdma_ctrl_create();
    if (NULL == dev->vdma_controller) {
        LOGGER__ERROR("Failed to allocate VDMA Controller\n");
        return false;
    }

    if (!hailo_vdma_ctrl_init(dev->vdma_controller, dev->pci_bdf,
                              dev->dev_handle, dev)) {
        LOGGER__ERROR("Failed Initializing VDMA Controller\n");
        return false;
    }

    LOGGER__INFO("Probing: Added board %0x-%0x\n", PCI_VENDOR_ID_HAILO,
                 PCI_DEVICE_ID_HAILO_HAILO8);
    return true;
}

/* ====================================================================
 * Capability management
 * ==================================================================== */

static bool hailo_check_bar_readability(struct hailo_device *dev)
{
    return hailo_pcie_is_device_connected(&dev->pcie_resources);
}

static pci_cap_t hailo_enable_capability(struct hailo_device *dev,
                                         pci_capid_t cap_id)
{
    int cap_index = pci_device_find_capid(dev->pci_bdf, cap_id);
    pci_cap_t pcie_cap = NULL;
    pci_err_t err;

    if (-1 == cap_index) {
        LOGGER__ERROR("cannot find PCIe capability ID %d\n", cap_id);
        return NULL;
    }

    if (PCI_ERR_OK != pci_device_read_cap(dev->pci_bdf, &pcie_cap, cap_index)) {
        LOGGER__ERROR("Couldn't read PCIe capability ID: %d\n", cap_id);
        return NULL;
    }

    if (!pci_device_cfg_cap_isenabled(dev->dev_handle, pcie_cap)) {
        err = pci_device_cfg_cap_enable(dev->dev_handle,
                                        pci_reqType_e_UNSPECIFIED, pcie_cap);
        if (PCI_ERR_OK != err) {
            LOGGER__ERROR("Couldn't enable PCIe capability ID %d\n", cap_id);
            free(pcie_cap);
            return NULL;
        }
        LOGGER__INFO("Enabled PCIe capability ID %d\n", cap_id);
    }

    return pcie_cap;
}

static bool hailo_disable_capability(struct hailo_device *dev,
                                     pci_capid_t cap_id)
{
    int cap_index = pci_device_find_capid(dev->pci_bdf, cap_id);
    pci_cap_t pcie_cap = NULL;
    pci_err_t err;

    if (-1 == cap_index) {
        LOGGER__ERROR("cannot find PCIe capability ID %d\n", cap_id);
        return false;
    }

    if (PCI_ERR_OK != pci_device_read_cap(dev->pci_bdf, &pcie_cap, cap_index)) {
        LOGGER__ERROR("Couldn't read PCIe capability ID: %d\n", cap_id);
        return false;
    }

    if (pci_device_cfg_cap_isenabled(dev->dev_handle, pcie_cap)) {
        err = pci_device_cfg_cap_disable(dev->dev_handle,
                                         pci_reqType_e_UNSPECIFIED, pcie_cap);
        if (PCI_ERR_OK != err) {
            LOGGER__ERROR("Couldn't disable PCIe capability ID: %d\n", cap_id);
            free(pcie_cap);
            return false;
        }
        LOGGER__INFO("Disabled PCIe capability ID: %d\n", cap_id);
    }

    free(pcie_cap);
    return true;
}

/* ====================================================================
 * Descriptor page size
 * ==================================================================== */

static int hailo_get_desc_page_size(struct hailo_device *dev,
    uint32_t *out_page_size, uint32_t force_desc_page_size)
{
    const uint32_t max_page_size = 32u * 1024u;
    const uint32_t page_size = (uint32_t)getpagesize();
    const uint32_t default_page_size = (page_size < max_page_size)
                                        ? page_size : max_page_size;
    pci_cap_t pcie_cap;
    cap_pcie_ctrl_reg_t dev_ctrl_reg;

    if (force_desc_page_size != 0) {
        if ((force_desc_page_size & (force_desc_page_size - 1)) != 0) {
            LOGGER__ERROR("force_desc_page_size must be power of 2\n");
            return -EINVAL;
        }
        if (force_desc_page_size > max_page_size) {
            LOGGER__ERROR("force_desc_page_size %d > max %u\n",
                          force_desc_page_size, max_page_size);
            return -EINVAL;
        }
        LOGGER__INFO("Probing: Force desc_page_size to %d (recommended %u)\n",
                     force_desc_page_size, page_size);
        *out_page_size = force_desc_page_size;
        return 0;
    }

    pcie_cap = hailo_enable_capability(dev, PCI_EXPRESS_CAP_ID);
    if (NULL == pcie_cap) {
        LOGGER__ERROR("ERROR enabling capability\n");
        return -EINVAL;
    }

    if (PCI_ERR_OK != cap_pcie_read_dev_ctrl_reg(pcie_cap, &dev_ctrl_reg)) {
        LOGGER__ERROR("Couldn't read DEVCTL capability\n");
        free(pcie_cap);
        return -EINVAL;
    }

    switch (dev_ctrl_reg & PCI_EXP_DEVCTL_READRQ) {
    case PCI_EXP_DEVCTL_READRQ_128B:
        LOGGER__INFO("Probing: desc_page_size 128 (recommended %u)\n",
                     default_page_size);
        *out_page_size = 128;
        break;
    case PCI_EXP_DEVCTL_READRQ_256B:
        LOGGER__INFO("Probing: desc_page_size 256 (recommended %u)\n",
                     default_page_size);
        *out_page_size = 256;
        break;
    default:
        LOGGER__INFO("Probing: desc_page_size %u (page_size=%u)\n",
                     default_page_size, page_size);
        *out_page_size = default_page_size;
        break;
    }

    free(pcie_cap);
    return 0;
}

/* ====================================================================
 * Firmware loading
 * ==================================================================== */

static int load_firmware_config(struct hailo_device *dev,
                                const struct hailo_config_constants *config)
{
    char firmware_config_path[256];
    uint8_t firmware_config_buf[HAILO_FIRMWARE_CONFIG_MAX_SIZE];
    size_t actual_buffer_size = HAILO_FIRMWARE_CONFIG_MAX_SIZE;
    int err;

    if (NULL == config->filename) {
        LOGGER__INFO("Config filename defined as NULL\n");
        return 0;
    }

    snprintf(firmware_config_path, sizeof(firmware_config_path),
             "%s/%s", HAILO_FIRMWARE_DIRECTORY, config->filename);

    memset(firmware_config_buf, 0, sizeof(firmware_config_buf));

    if (0 != access(firmware_config_path, R_OK)) {
        LOGGER__INFO("Firmware config file: %s not detected\n",
                     firmware_config_path);
        return 0;
    }

    if (0 != (err = read_file_content(firmware_config_buf, &actual_buffer_size,
                                      firmware_config_path))) {
        LOGGER__ERROR("Failed reading board config, errno: %d\n", err);
        return err;
    }

    if (0 > (err = hailo_pcie_write_config_common(&dev->pcie_resources,
                        firmware_config_buf, actual_buffer_size, config))) {
        LOGGER__ERROR("Failed writing board config, err = %d\n", err);
        return err;
    }

    return 0;
}

static int write_firmware(struct hailo_device *dev, const char *filename)
{
    char firmware_path[256];
    uint8_t firmware_buf[HAILO_FIRMWARE_MAX_SIZE];
    size_t actual_buffer_size = HAILO_FIRMWARE_MAX_SIZE;
    int err;

    assert(NULL != filename);

    snprintf(firmware_path, sizeof(firmware_path),
             "%s/%s", HAILO_FIRMWARE_DIRECTORY, filename);

    memset(firmware_buf, 0, sizeof(firmware_buf));

    if (0 != (err = read_file_content(firmware_buf, &actual_buffer_size,
                                      firmware_path))) {
        LOGGER__ERROR("Failed Reading firmware, errno: %d\n", err);
        return err;
    }

    if (0 > (err = hailo_pcie_write_firmware(&dev->pcie_resources,
                                             firmware_buf,
                                             actual_buffer_size))) {
        LOGGER__ERROR("Failed writing firmware, errno: %d\n", err);
        return err;
    }

    return 0;
}

static int load_firmware(struct hailo_device *dev)
{
    int err;

    if (hailo_pcie_is_firmware_loaded(&dev->pcie_resources)) {
        LOGGER__INFO("Firmware was already loaded\n");
        return 0;
    }

    hailo_pcie_disable_interrupts(&dev->pcie_resources);

    if (0 != (err = load_firmware_config(dev,
            hailo_pcie_get_board_config_constants(
                dev->pcie_resources.board_type)))) {
        LOGGER__ERROR("Failed writing board config, error: %d\n", err);
        return err;
    }

    if (0 != (err = load_firmware_config(dev,
            hailo_pcie_get_user_config_constants(
                dev->pcie_resources.board_type)))) {
        LOGGER__ERROR("Failed writing user config, error: %d\n", err);
        return err;
    }

    if (0 != (err = write_firmware(dev,
            hailo_pcie_get_fw_filename(dev->pcie_resources.board_type)))) {
        LOGGER__ERROR("Failed writing firmware, error: %d\n", err);
        return err;
    }

    if (!hailo_pcie_wait_for_firmware(&dev->pcie_resources)) {
        LOGGER__ERROR("Timeout waiting for firmware..\n");
        return -ETIMEDOUT;
    }

    LOGGER__INFO("Successfully loaded firmware..\n");
    hailo_pcie_enable_interrupts(&dev->pcie_resources);
    return 0;
}

/* ====================================================================
 * Interrupt handling
 * ==================================================================== */

static void irq_handler(struct hailo_device *dev)
{
    uint32_t bitmask, vdma_bitmap;

    /* Atomic exchange – C11 _Atomic not needed since ISR thread is sole consumer */
    bitmask    = dev->interrupt_bitmask;
    dev->interrupt_bitmask = 0;
    vdma_bitmap = dev->interrupt_vdma_channels_bitmap;
    dev->interrupt_vdma_channels_bitmap = 0;

    if (bitmask & FW_CONTROL) {
        hailo_completion_complete(&dev->fw_control_completion);
    }

    if (bitmask & FW_NOTIFICATION) {
        firmware_notification_irq_handler(dev);
    }

    if (0 != vdma_bitmap) {
        hailo_vdma_ctrl_irq_handler(dev->vdma_controller, vdma_bitmap);
    }
}

static const struct sigevent *hailo_isr_handler(void *arg, int id)
{
    struct hailo_device *dev = (struct hailo_device *)arg;
    struct hailo_pcie_interrupt_source irq_source;
    bool got_interrupt;
    struct sigevent *return_val = NULL;

    (void)id;

    while (1) {
        if (!hailo_check_bar_readability(dev)) {
            return NULL;
        }

        memset(&irq_source, 0, sizeof(irq_source));
        got_interrupt = hailo_pcie_read_interrupt(&dev->pcie_resources,
                                                  &irq_source);
        if (!got_interrupt) {
            break;
        }

        return_val = &dev->event;
        dev->interrupt_bitmask              |= irq_source.interrupt_bitmask;
        dev->interrupt_vdma_channels_bitmap |= irq_source.vdma_channels_bitmap;
    }

    return return_val;
}

static void *hailo_interrupts_thread(void *arg)
{
    struct hailo_device *dev = (struct hailo_device *)arg;
    int isr_id;
    int res;
    struct sched_param sp;

    ThreadCtl(_NTO_TCTL_IO, NULL);

    isr_id = InterruptAttachThread(dev->pci_irq, _NTO_INTR_FLAGS_NO_UNMASK);
    if (-1 == isr_id) {
        LOGGER__ERROR("CRITICAL: Failed attaching Interrupt Handler, errno: %d\n",
                      errno);
        return NULL;
    }

    dev->isr_thread_running = true;
    sp.sched_priority = 254;
    pthread_setschedparam(pthread_self(), SCHED_HIGH_PRIORITY_IST, &sp);

    while (dev->isr_thread_running) {
        res = InterruptWait(_NTO_INTR_WAIT_FLAGS_UNMASK, NULL);
        if (-1 != res) {
            hailo_isr_handler(arg, isr_id);
            irq_handler(dev);
        } else {
            LOGGER__ERROR("Error waiting for interrupt, errno %d\n", errno);
            break;
        }
    }

    if (-1 == InterruptDetach(isr_id)) {
        LOGGER__ERROR("ERROR detaching from interrupt, errno: %d\n", errno);
    }

    return NULL;
}

static int hailo_enable_interrupts(struct hailo_device *dev)
{
    int err = 0;
    pci_cap_t pcie_cap;
    pci_irq_t pci_irq;
    int nirq = 1;

    if (dev->interrupts_enabled) {
        LOGGER__CRITICAL("Failed enabling interrupts (already enabled)\n");
        return -EINVAL;
    }

    hailo_pcie_enable_interrupts(&dev->pcie_resources);
    LOGGER__INFO("Enabled PCIE interrupts\n");

    pcie_cap = hailo_enable_capability(dev, MSI_CAP_ID);
    if (NULL == pcie_cap) {
        LOGGER__ERROR("ERROR enabling MSI capability\n");
        return -EINVAL;
    }
    LOGGER__INFO("Enabled MSI interrupt\n");
    free(pcie_cap);

    if (PCI_ERR_OK != (err = pci_device_read_irq(dev->dev_handle, &nirq,
                                                  &pci_irq))) {
        LOGGER__ERROR("Couldn't read IRQs, error: %d\n", err);
        return err;
    }
    dev->pci_irq = pci_irq;

    SIGEV_INTR_INIT(&dev->event);

    if (0 != (err = pthread_create(&dev->isr_thread, NULL,
                                   hailo_interrupts_thread, dev))) {
        LOGGER__ERROR("ERROR creating ISR thread, errno: %d\n", err);
        return -EINVAL;
    }

    LOGGER__INFO("IRQ enabled %u\n", dev->pci_irq);
    return 0;
}

/* ====================================================================
 * Firmware control
 * ==================================================================== */

static int fw_control(struct hailo_device *dev, struct hailo_fw_control *command)
{
    int err;

    pthread_mutex_lock(&dev->fw_control_mutex);

    hailo_completion_reinit(&dev->fw_control_completion);

    err = hailo_pcie_write_firmware_control(&dev->pcie_resources, command);
    if (err < 0) {
        LOGGER__ERROR("Failed writing fw control, error: %d\n", err);
        pthread_mutex_unlock(&dev->fw_control_mutex);
        return err;
    }

    if (!hailo_completion_wait_timeout(&dev->fw_control_completion,
                                       command->timeout_ms)) {
        LOGGER__ERROR("fw_control timeout (timeout_ms=%d)\n",
                      command->timeout_ms);
        pthread_mutex_unlock(&dev->fw_control_mutex);
        return -ETIMEDOUT;
    }

    err = hailo_pcie_read_firmware_control(&dev->pcie_resources, command);
    if (err < 0) {
        LOGGER__ERROR("Failed reading fw control, error: %d\n", err);
    }

    pthread_mutex_unlock(&dev->fw_control_mutex);
    return err;
}

/* ====================================================================
 * Notification handling
 * ==================================================================== */

static void firmware_notification_irq_handler(struct hailo_device *dev)
{
    struct hailo_notification_wait *n;
    int err;

    InterruptLock(&dev->notification_spinlock);
    err = hailo_pcie_read_firmware_notification(&dev->pcie_resources,
                                                &dev->notification_cache);
    InterruptUnlock(&dev->notification_spinlock);

    if (err >= 0) {
        InterruptLock(&dev->notification_wait_list_spinlock);
        for (n = dev->notification_wait_list; n; n = n->next) {
            hailo_completion_complete(&n->notification_completion);
        }
        InterruptUnlock(&dev->notification_wait_list_spinlock);
    }
}

static int add_notification_wait(struct hailo_device *dev, void *context_id)
{
    struct hailo_notification_wait *nw =
        (struct hailo_notification_wait *)calloc(1, sizeof(*nw));
    if (NULL == nw) {
        LOGGER__ERROR("Failed to allocate notification wait structure.\n");
        return -ENOMEM;
    }

    nw->context_id  = context_id;
    nw->is_disabled = false;
    hailo_completion_init(&nw->notification_completion);

    HAILO_SLIST_PUSH_FRONT(&dev->notification_wait_list, nw);
    return 0;
}

static int get_notification_wait_thread(struct hailo_device *dev,
    void *context_id, struct hailo_notification_wait **out)
{
    struct hailo_notification_wait *n;
    for (n = dev->notification_wait_list; n; n = n->next) {
        if (context_id == n->context_id) {
            *out = n;
            return 0;
        }
    }
    LOGGER__ERROR("Error getting notification wait thread for context %p\n",
                  context_id);
    return -EFAULT;
}

static int disable_notification(struct hailo_device *dev,
                                resmgr_context_t *ctp, void *context_id)
{
    struct hailo_notification_wait *n;
    for (n = dev->notification_wait_list; n; n = n->next) {
        if (context_id == n->context_id) {
            n->is_disabled = true;
            hailo_completion_complete(&n->notification_completion);
            break;
        }
    }
    return hailo_device_send_response(dev, ctp, NULL, 0);
}

static int read_notification(struct hailo_device *dev, resmgr_context_t *ctp,
                             void *context_id)
{
    int err;
    struct hailo_notification_wait *current_waiting = NULL;
    struct hailo_d2h_notification notification;

    err = get_notification_wait_thread(dev, context_id, &current_waiting);
    if (0 != err) {
        LOGGER__ERROR("Error getting notification wait thread, error %d\n", err);
        return hailo_device_send_status(dev, ctp, err);
    }
    current_waiting->is_disabled = true; /* Special case here as we want to disable the wait thread becasue Hailo8/Hailo8l Raspi5 AI HAT+ has no sensors to forward notification of Hailo device*/

    if (current_waiting->is_disabled) {
        LOGGER__INFO("HAILO_READ_NOTIFICATION, wait thread disabled for "
                     "context_id=%p\n", context_id);
        return hailo_device_send_status(dev, ctp, -EINVAL);
    }

    /* Unlock general ioctl mutex + iofunc attr while we sleep */
    pthread_mutex_unlock(&dev->ioctl_mutex);

    if (EOK != (err = iofunc_attr_unlock((iofunc_attr_t *)&s_attr))) {
        LOGGER__ERROR("Error unlocking iofunc attributes, error %d\n", err);
        return hailo_device_send_status(dev, ctp, err);
    }

    hailo_completion_wait(&current_waiting->notification_completion);

    if (EOK != (err = iofunc_attr_lock((iofunc_attr_t *)&s_attr))) {
        LOGGER__ERROR("Error locking iofunc attributes, error %d\n", err);
        return hailo_device_send_status(dev, ctp, err);
    }

    pthread_mutex_lock(&dev->ioctl_mutex);

    hailo_completion_reinit(&current_waiting->notification_completion);

    ThreadCtl(_NTO_TCTL_IO, 0);
    InterruptLock(&dev->notification_spinlock);
    if (dev->notification_cache.buffer_len > MAX_NOTIFICATION_LENGTH) {
        LOGGER__INFO("HAILO_READ_NOTIFICATION, cache buffer len %u > max %u\n",
                     (unsigned)dev->notification_cache.buffer_len,
                     MAX_NOTIFICATION_LENGTH);
        InterruptUnlock(&dev->notification_spinlock);
        return hailo_device_send_status(dev, ctp, -EINVAL);
    }

    notification.buffer_len = dev->notification_cache.buffer_len;
    memcpy(notification.buffer, dev->notification_cache.buffer,
           notification.buffer_len);
    InterruptUnlock(&dev->notification_spinlock);

    return hailo_device_send_response(dev, ctp, &notification,
                                      sizeof(notification));
}

static void clear_notification_wait_list(struct hailo_device *dev,
                                         void *context_id)
{
    struct hailo_notification_wait *n;
    ThreadCtl(_NTO_TCTL_IO, 0);
    InterruptLock(&dev->notification_wait_list_spinlock);

    for (n = dev->notification_wait_list; n; n = n->next) {
        if (context_id == n->context_id) {
            HAILO_SLIST_REMOVE(&dev->notification_wait_list, n,
                               struct hailo_notification_wait);
            hailo_completion_destroy(&n->notification_completion);
            free(n);
            break;
        }
    }

    InterruptUnlock(&dev->notification_wait_list_spinlock);
}

/* ====================================================================
 * VDMA context management
 * ==================================================================== */

static int add_vdma_context(struct hailo_device *dev, void *vdma_context_id)
{
    struct hailo_vdma_context *ctx =
        (struct hailo_vdma_context *)calloc(1, sizeof(*ctx));
    if (NULL == ctx) {
        LOGGER__ERROR("Failed to allocate hailo vdma context structure.\n");
        return -ENOMEM;
    }

    hailo_vdma_ctrl_context_init(ctx, vdma_context_id);
    HAILO_SLIST_PUSH_FRONT(&dev->vdma_contexts_list, ctx);
    return 0;
}

static struct hailo_vdma_context *find_vdma_context(struct hailo_device *dev,
                                                    void *vdma_context_id)
{
    struct hailo_vdma_context *c;
    for (c = dev->vdma_contexts_list; c; c = c->next) {
        if (c->vdma_context_id == vdma_context_id)
            return c;
    }
    return NULL;
}

static int release_vdma_context(struct hailo_device *dev,
                                void *vdma_context_id)
{
    struct hailo_vdma_context *c;
    for (c = dev->vdma_contexts_list; c; c = c->next) {
        if (c->vdma_context_id == vdma_context_id) {
            hailo_vdma_ctrl_context_destroy(dev->vdma_controller, c);
            HAILO_SLIST_REMOVE(&dev->vdma_contexts_list, c,
                               struct hailo_vdma_context);
            free(c);
            return 0;
        }
    }
    return -EINVAL;
}

/* ====================================================================
 * IOCTL dispatch
 * ==================================================================== */

static int general_ioctl_impl(struct hailo_device *dev, resmgr_context_t *ctp,
                              io_devctl_t *msg, iofunc_ocb_t *ocb)
{
    switch (msg->i.dcmd) {
    case HAILO_MEMORY_TRANSFER:
        return memory_transfer(dev, ctp, msg);
    case HAILO_FW_CONTROL:
        return hailo_fw_control_ioctl(dev, ctp, msg);
    case HAILO_READ_NOTIFICATION:
        return read_notification(dev, ctp, ocb);
    case HAILO_DISABLE_NOTIFICATION:
        return disable_notification(dev, ctp, ocb);
    case HAILO_QUERY_DEVICE_PROPERTIES:
        return hailo_query_device_properties(dev, ctp);
    case HAILO_QUERY_DRIVER_INFO:
        return hailo_query_driver_info(dev, ctp);
    case HAILO_READ_LOG:
        return read_log(dev, ctp, msg);
    default:
        LOGGER__ERROR("Invalid general ioctl code 0x%d\n", msg->i.dcmd);
        return -EINVAL;
    }
}

static int ioctl_impl(struct hailo_device *dev, resmgr_context_t *ctp,
                      io_devctl_t *msg, iofunc_ocb_t *ocb)
{
    struct hailo_vdma_context *context;

    pthread_mutex_lock(&dev->ioctl_mutex);

    if (HAILO_GENERAL_IOCTL_MAGIC ==
        (get_device_command(msg->i.dcmd) >> DCMD_CODE_SHIFT_AMOUNT)) {
        int ret = general_ioctl_impl(dev, ctp, msg, ocb);
        pthread_mutex_unlock(&dev->ioctl_mutex);
        return ret;
    }
    else if (HAILO_VDMA_IOCTL_MAGIC ==
             (get_device_command(msg->i.dcmd) >> DCMD_CODE_SHIFT_AMOUNT)) {
        context = find_vdma_context(dev, ocb);
        if (NULL == context) {
            LOGGER__ERROR("Error finding VDMA context\n");
            pthread_mutex_unlock(&dev->ioctl_mutex);
            return -EINVAL;
        }
        int ret = hailo_vdma_ctrl_ioctl_impl(dev->vdma_controller, context,
                                              ctp, msg, (iofunc_attr_t *)&s_attr);
        pthread_mutex_unlock(&dev->ioctl_mutex);
        return ret;
    }
    else if ((HAILO_NON_LINUX_IOCTL_MAGIC ==
              (get_device_command(msg->i.dcmd) >> DCMD_CODE_SHIFT_AMOUNT)) &&
             (HAILO_NON_LINUX_DESC_LIST_MMAP == msg->i.dcmd)) {
        context = find_vdma_context(dev, ocb);
        if (NULL == context) {
            LOGGER__ERROR("Error finding VDMA context\n");
            pthread_mutex_unlock(&dev->ioctl_mutex);
            return -EINVAL;
        }
        int ret = hailo_vdma_ctrl_desc_list_mmap(dev->vdma_controller, context,
                                                  ctp, msg);
        pthread_mutex_unlock(&dev->ioctl_mutex);
        return ret;
    }
    else {
        LOGGER__ERROR("Invalid ioctl class 0x%d\n",
                      get_device_command(msg->i.dcmd));
        pthread_mutex_unlock(&dev->ioctl_mutex);
        return -EINVAL;
    }
}

/* ====================================================================
 * Resource manager callbacks
 * ==================================================================== */

int hailo_device_io_devctl(resmgr_context_t *ctp, io_devctl_t *msg,
                           iofunc_ocb_t *ocb)
{
    struct hailo_device *dev = ocb->attr->hailo_dev;
    return ioctl_impl(dev, ctp, msg, ocb);
}

int hailo_device_open_func(resmgr_context_t *ctp, io_open_t *msg,
                           IOFUNC_ATTR_T *handle, void *extra)
{
    struct hailo_device *dev = handle->hailo_dev;
    int err = 0;
    int ret;
    iofunc_ocb_t *ocb;

    pthread_mutex_lock(&dev->ioctl_mutex);

    ret = iofunc_open_default(ctp, msg, (iofunc_attr_t *)handle, extra);
    if (EOK != ret) {
        LOGGER__ERROR("Error creating OCB, Error: %d\n", ret);
        pthread_mutex_unlock(&dev->ioctl_mutex);
        return hailo_device_send_status(dev, ctp, ret);
    }

    ocb = (iofunc_ocb_t *)resmgr_ocb(ctp);
    if (NULL == ocb) {
        LOGGER__ERROR("Error could not find OCB\n");
        pthread_mutex_unlock(&dev->ioctl_mutex);
        return hailo_device_send_status(dev, ctp, err);
    }

    if (0 != (err = add_notification_wait(dev, ocb))) {
        LOGGER__ERROR("Error adding notification wait, error: %d\n", err);
        iofunc_close_ocb(ctp, ocb, (iofunc_attr_t *)handle);
        pthread_mutex_unlock(&dev->ioctl_mutex);
        return hailo_device_send_status(dev, ctp, err);
    }

    if (0 != (err = add_vdma_context(dev, ocb))) {
        LOGGER__ERROR("Error adding vdma context, error: %d\n", err);
        iofunc_close_ocb(ctp, ocb, (iofunc_attr_t *)handle);
        pthread_mutex_unlock(&dev->ioctl_mutex);
        return hailo_device_send_status(dev, ctp, err);
    }

    pthread_mutex_unlock(&dev->ioctl_mutex);
    return ret;
}

int hailo_device_close_func(resmgr_context_t *ctp, io_close_t *msg,
                            RESMGR_OCB_T *ocb)
{
    struct hailo_device *dev = ocb->attr->hailo_dev;
    int err;

    pthread_mutex_lock(&dev->ioctl_mutex);

    clear_notification_wait_list(dev, ocb);

    err = release_vdma_context(dev, ocb);
    if (0 != err) {
        LOGGER__WARN("Could not find VDMA Context to delete, errno: %d\n", err);
    }

    pthread_mutex_unlock(&dev->ioctl_mutex);

    return iofunc_close_dup_default(ctp, msg, ocb);
}

/* ====================================================================
 * Resource manager init / cleanup / threadpool
 * ==================================================================== */

int hailo_device_init_resource_manager(struct hailo_device *dev)
{
    int err = 0;
    resmgr_attr_t resmgr_attr;
    thread_pool_attr_t pool_attr;
    char device_path[128];

    dev->resource_manager_dpp = dispatch_create();
    if (NULL == dev->resource_manager_dpp) {
        err = errno;
        LOGGER__ERROR("Unable to allocate dispatch handle, errno: %d.\n", err);
        return -err;
    }

    memset(&resmgr_attr, 0, sizeof(resmgr_attr));
    resmgr_attr.nparts_max  = RESOURCE_MANAGER_NUMBER_IOV_PARTS;
    resmgr_attr.msg_max_size = RESOURCE_MANAGER_MINIMUM_BUFFER_SIZE;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &s_connect_funcs,
                     _RESMGR_IO_NFUNCS, &s_io_funcs);

    s_io_funcs.devctl       = hailo_device_io_devctl;
    s_connect_funcs.open    = hailo_device_open_func;
    s_io_funcs.close_dup    = hailo_device_close_func;

    iofunc_attr_init((iofunc_attr_t *)&s_attr,
                     S_IFNAM | RESOURCE_MANAGER_PERMISSIONS, 0, 0);
    s_attr.hailo_dev = dev;

    snprintf(device_path, sizeof(device_path),
             "%s%s", HAILO_RESOURCE_MANAGER_PATH, HAILO_DEVICE_NAME);

    dev->resource_manager_id = resmgr_attach(dev->resource_manager_dpp,
        &resmgr_attr, device_path, _FTYPE_ANY, 0,
        &s_connect_funcs, &s_io_funcs, &s_attr);
    if (FAILURE_STATUS == dev->resource_manager_id) {
        err = errno;
        LOGGER__ERROR("Unable to attach resource manager, errno %d.\n", err);
        return -err;
    }

    memset(&pool_attr, 0, sizeof(pool_attr));
    pool_attr.attr = (pthread_attr_t *)malloc(sizeof(pthread_attr_t));
    pthread_attr_init(pool_attr.attr);
    pthread_attr_setstacksize(pool_attr.attr, 8192);
    pool_attr.handle        = dev->resource_manager_dpp;
    pool_attr.context_alloc = dispatch_context_alloc;
    pool_attr.block_func    = dispatch_block;
    pool_attr.unblock_func  = dispatch_unblock;
    pool_attr.handler_func  = dispatch_handler;
    pool_attr.context_free  = dispatch_context_free;
    pool_attr.lo_water      = RESOURCE_MANAGER_THREAD_POOL_LO_WATER;
    pool_attr.hi_water      = RESOURCE_MANAGER_THREAD_POOL_HI_WATER;
    pool_attr.increment     = RESOURCE_MANAGER_THREAD_POOL_INCREMENT;
    pool_attr.maximum       = RESOURCE_MANAGER_NUMBER_THREADS;
    pool_attr.tid_name      = "HAILO_TP";

    dev->resource_manager_tpp = thread_pool_create(&pool_attr,
                                                   POOL_FLAG_USE_SELF);
    if (NULL == dev->resource_manager_tpp) {
        err = errno;
        LOGGER__ERROR("Unable to initialize thread pool, errno: %d.\n", err);
        return -err;
    }

    return 0;
}

static int cleanup_resource_manager(struct hailo_device *dev)
{
    int err = 0;

    if ((NULL != dev->resource_manager_tpp) &&
        (0 != thread_pool_destroy(dev->resource_manager_tpp))) {
        LOGGER__ERROR("Error destroying thread pool.\n");
        err = -EFAULT;
    }

    if ((INVALID_RESOURCE_MANAGER_HANDLE != dev->resource_manager_id) &&
        (0 != resmgr_detach(dev->resource_manager_dpp,
                            dev->resource_manager_id,
                            _RESMGR_DETACH_ALL))) {
        if (0 == err) err = -errno;
        LOGGER__ERROR("Error detaching resource manager: %d.\n", errno);
    }

    if ((NULL != dev->resource_manager_dpp) &&
        (0 != dispatch_destroy(dev->resource_manager_dpp))) {
        if (0 == err) err = -errno;
        LOGGER__ERROR("Error destroying dispatch: %d.\n", errno);
    }

    return err;
}

void hailo_device_start_resource_manager_threadpool(struct hailo_device *dev)
{
    thread_pool_start(dev->resource_manager_tpp);
}

/* ====================================================================
 * Message response helpers
 * ==================================================================== */

int hailo_device_send_response(struct hailo_device *dev, resmgr_context_t *ctp,
                               void *response, size_t response_size)
{
    struct _io_devctl_reply *reply = (struct _io_devctl_reply *)ctp->msg;
    (void)dev;

    if ((NULL != response) && (0 != response_size)) {
        memcpy(_DEVCTL_DATA(*reply), response, response_size);
    }

    memset(reply, 0, sizeof(*reply));
    reply->nbytes  = (unsigned)response_size;
    reply->ret_val = 0;
    SETIOV(ctp->iov, reply, sizeof(*reply) + response_size);
    return (_RESMGR_NPARTS(1));
}

int hailo_device_send_status(struct hailo_device *dev, resmgr_context_t *ctp,
                             int status)
{
    struct _io_devctl_reply *reply = (struct _io_devctl_reply *)ctp->msg;
    (void)dev;

    memset(reply, 0, sizeof(*reply));
    reply->nbytes  = 0;
    reply->ret_val = status;
    SETIOV(ctp->iov, reply, sizeof(*reply));
    return (_RESMGR_NPARTS(1));
}

int hailo_device_send_array_response(struct hailo_device *dev,
                                     resmgr_context_t *ctp,
                                     size_t response_size, void *response)
{
    struct _io_devctl_reply *reply = (struct _io_devctl_reply *)ctp->msg;
    unsigned nbytes = (unsigned)response_size;
    uint32_t amount_iov_parts;
    uint32_t i;
    (void)dev;

    amount_iov_parts = ((nbytes - 1) / RESOURCE_MANAGER_MINIMUM_BUFFER_SIZE) + 1;
    amount_iov_parts++;

    if (RESOURCE_MANAGER_NUMBER_IOV_PARTS < amount_iov_parts) {
        LOGGER__ERROR("Need %d IOV parts, max is %d\n",
                      amount_iov_parts, RESOURCE_MANAGER_NUMBER_IOV_PARTS);
        return -EINVAL;
    }

    memset(reply, 0, sizeof(*reply));
    reply->nbytes  = nbytes;
    reply->ret_val = 0;
    SETIOV(&ctp->iov[0], reply, sizeof(*reply));

    for (i = 0; i < amount_iov_parts - 1; i++) {
        uint32_t iov_size;
        if (i < (amount_iov_parts - 2)) {
            iov_size = RESOURCE_MANAGER_MINIMUM_BUFFER_SIZE;
        } else {
            iov_size = (uint32_t)(response_size -
                        (size_t)i * RESOURCE_MANAGER_MINIMUM_BUFFER_SIZE);
        }
        SETIOV(&ctp->iov[i + 1],
               (uint8_t *)response + (size_t)i * RESOURCE_MANAGER_MINIMUM_BUFFER_SIZE,
               iov_size);
    }

    return (_RESMGR_NPARTS(amount_iov_parts));
}

/* ====================================================================
 * IOCTL: query driver info / device properties
 * ==================================================================== */

static int hailo_query_driver_info(struct hailo_device *dev,
                                   resmgr_context_t *ctp)
{
    struct hailo_driver_info info;
    info.major_version    = HAILO_DRV_VER_MAJOR;
    info.minor_version    = HAILO_DRV_VER_MINOR;
    info.revision_version = HAILO_DRV_VER_REVISION;

    LOGGER__INFO("HAILO_QUERY_DRIVER_INFO: major=%u, minor=%u, revision=%u\n",
                 info.major_version, info.minor_version, info.revision_version);
    return hailo_device_send_response(dev, ctp, &info, sizeof(info));
}

static int hailo_query_device_properties(struct hailo_device *dev,
                                         resmgr_context_t *ctp)
{
    struct hailo_device_properties props;
    memset(&props, 0, sizeof(props));
    props.desc_max_page_size = (uint16_t)dev->desc_page_size;
    props.allocation_mode    = HAILO_ALLOCATION_MODE_USERSPACE;
    props.dma_type           = HAILO_DMA_TYPE_PCIE;
    props.dma_engines_count  = HAILO_PCIE_DMA_ENGINES_COUNT;
    props.is_fw_loaded       = hailo_pcie_is_firmware_loaded(&dev->pcie_resources);
    props.resource_manager_pid = getpid();

    LOGGER__INFO("HAILO_QUERY_DEVICE_PROPERTIES: desc_max_page_size=%u\n",
                 dev->desc_page_size);
    return hailo_device_send_response(dev, ctp, &props, sizeof(props));
}

/* ====================================================================
 * IOCTL: memory transfer, fw control, read log
 * ==================================================================== */

static int memory_transfer(struct hailo_device *dev, resmgr_context_t *ctp,
                           io_devctl_t *msg)
{
    int err = 0;
    struct hailo_memory_transfer_params *transfer;

    if (sizeof(dev->memory_transfer_params) !=
        resmgr_msgread(ctp, &dev->memory_transfer_params,
                       sizeof(dev->memory_transfer_params), sizeof(msg->i))) {
        err = errno;
        LOGGER__ERROR("Error reading memory transfer message, errno: %d\n", err);
        return hailo_device_send_status(dev, ctp, -err);
    }

    transfer = &dev->memory_transfer_params;
    err = hailo_pcie_memory_transfer(&dev->pcie_resources, transfer);
    if (0 != err) {
        LOGGER__ERROR("Error on memory transfer, error: %d\n", err);
        return hailo_device_send_status(dev, ctp, err);
    }

    return hailo_device_send_array_response(dev, ctp, sizeof(*transfer),
                                            transfer);
}

static int hailo_fw_control_ioctl(struct hailo_device *dev,
                                  resmgr_context_t *ctp, io_devctl_t *msg)
{
    int err;
    struct hailo_fw_control *command =
        (struct hailo_fw_control *)_DEVCTL_DATA(msg->i);

    err = fw_control(dev, command);
    if (0 != err) {
        LOGGER__ERROR("Error with FW control, err %d\n", err);
        return hailo_device_send_status(dev, ctp, err);
    }

    return hailo_device_send_response(dev, ctp, command, sizeof(*command));
}

static int read_log(struct hailo_device *dev, resmgr_context_t *ctp,
                    io_devctl_t *msg)
{
    int err;
    struct hailo_read_log_params *params =
        (struct hailo_read_log_params *)_DEVCTL_DATA(msg->i);

    err = (int)hailo_pcie_read_firmware_log(&dev->pcie_resources, params);
    if (err < 0) {
        LOGGER__ERROR("HAILO_READ_LOG failed with error: %d\n", err);
        return hailo_device_send_status(dev, ctp, err);
    }

    return hailo_device_send_response(dev, ctp, params, sizeof(*params));
}
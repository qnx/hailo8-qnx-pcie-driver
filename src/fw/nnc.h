// SPDX-License-Identifier: GPL-2.0
/**
 * Copyright (c) 2026 BlackBerry Limited. All rights reserved.
 **/

#ifndef _HAILO_QNX_DEVICE_H_
#define _HAILO_QNX_DEVICE_H_

#include "common/hailo_devctl_common.h"
#include "pcie/ep_pcie.h"
#include "qnx/qnx_utils.h"
#include "pcie/ep_vdma_struct.h"
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/mman.h>
#include <smmu.h>
#include <stdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <pci/pci.h>
#include <pci/pci_ccode.h>
#include <pci/pci_id.h>
#include <pci/cap_pcie.h>
#include <pci/cap_msi.h>

/*
 * Must be defined before including <sys/iofunc.h> and <sys/dispatch.h>
 * so that the QNX resource-manager framework picks up our extended attr.
 */
#define THREAD_POOL_PARAM_T dispatch_context_t

struct hailo_iofunc_attr;
#define IOFUNC_ATTR_T struct hailo_iofunc_attr

#include <sys/iofunc.h>
#include <sys/dispatch.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declaration */
struct hailo_vdma_controller;

/* ====================================================================
 * BAR descriptor
 * ==================================================================== */
struct hailo_bar {
    uintptr_t   mapped_address;
    uintptr_t   phys_address;
    uint64_t    length;
};

/* ====================================================================
 * ISR thread argument
 * ==================================================================== */
typedef struct hailo_isr_arg {
    void *arg;
    int   id;
} hailo_isr_arg_t;

/* ====================================================================
 * Device constants
 * ==================================================================== */
#define HAILO_FIRMWARE_DIRECTORY        "/lib/firmware"
#define HAILO_RESOURCE_MANAGER_PATH     "/dev/"
#define HAILO_DEVICE_NAME               "hailo"
#define HAILO_FIRMWARE_MAX_SIZE         (500000u)
#define HAILO_FIRMWARE_CONFIG_MAX_SIZE  \
    HAILO_MAX(PCIE_HAILO8_BOARD_CFG_MAX_SIZE, PCIE_HAILO8_FW_CFG_MAX_SIZE)

/* ====================================================================
 * hailo_device structure
 * ==================================================================== */
struct hailo_device {
    pci_bdf_t                   pci_bdf;
    pci_devhdl_t                dev_handle;
    pci_irq_t                   pci_irq;
    struct hailo_bar            bars[MAX_BAR];
    struct hailo_pcie_resources pcie_resources;
    bool                        interrupts_enabled;
    bool                        resources_initialized;

    /* Firmware control */
    pthread_mutex_t             fw_control_mutex;
    hailo_completion_t          fw_control_completion;

    /* Interrupt infrastructure */
    struct sigevent             event;
    uint32_t                    desc_page_size;

    /* Resource manager */
    int                         resource_manager_id;
    dispatch_t                 *resource_manager_dpp;
    thread_pool_t              *resource_manager_tpp;

    /* General ioctl serialisation */
    pthread_mutex_t             ioctl_mutex;

    /* Notification */
    intrspin_t                  notification_spinlock;
    struct hailo_d2h_notification notification_cache;
    struct hailo_memory_transfer_params memory_transfer_params;
    struct hailo_notification_wait     *notification_wait_list;   /* head */
    intrspin_t                  notification_wait_list_spinlock;

    /* VDMA */
    struct hailo_vdma_controller *vdma_controller;
    struct hailo_vdma_context    *vdma_contexts_list;             /* head */

    /* ISR thread */
    pthread_t                   isr_thread;
    volatile bool               isr_thread_running;
    volatile uint32_t           interrupt_bitmask;
    volatile uint32_t           interrupt_vdma_channels_bitmap;
};

/* ====================================================================
 * Extended IOFUNC_ATTR (resource-manager attribute with device pointer)
 * ==================================================================== */
struct hailo_iofunc_attr {
    iofunc_attr_t        attr;          /* must be first */
    struct hailo_device *hailo_dev;
};

/* ====================================================================
 * hailo_device APIs
 * ==================================================================== */

void hailo_device_init(struct hailo_device *dev);
void hailo_device_destroy(struct hailo_device *dev);
bool hailo_device_probe(struct hailo_device *dev);
int  hailo_device_init_resource_manager(struct hailo_device *dev);
void hailo_device_start_resource_manager_threadpool(struct hailo_device *dev);

/* Message helpers */
int hailo_device_send_response(struct hailo_device *dev, resmgr_context_t *ctp,
                               void *response, size_t response_size);
int hailo_device_send_status(struct hailo_device *dev, resmgr_context_t *ctp,
                             int status);
int hailo_device_send_array_response(struct hailo_device *dev,
                                     resmgr_context_t *ctp,
                                     size_t response_size, void *response);

/* Accessors for VDMAController use */
static inline struct hailo_bar hailo_device_get_bar(struct hailo_device *dev,
                                                    size_t index)
{
    return dev->bars[index];
}

static inline struct hailo_pcie_resources *
hailo_device_get_pcie_resources(struct hailo_device *dev)
{
    return &dev->pcie_resources;
}

static inline pthread_mutex_t *
hailo_device_get_general_mutex(struct hailo_device *dev)
{
    return &dev->ioctl_mutex;
}

/* ====================================================================
 * Resource-manager callbacks
 * ==================================================================== */
int hailo_device_io_devctl(resmgr_context_t *ctp, io_devctl_t *msg,
                           iofunc_ocb_t *ocb);
int hailo_device_open_func(resmgr_context_t *ctp, io_open_t *msg,
                           IOFUNC_ATTR_T *handle, void *extra);
int hailo_device_close_func(resmgr_context_t *ctp, io_close_t *msg,
                            RESMGR_OCB_T *ocb);

#ifdef __cplusplus
}
#endif

#endif /* _HAILO_QNX_DEVICE_H_ */

// SPDX-License-Identifier: GPL-2.0
/**
 * Copyright (c) 2026 BlackBerry Limited. All rights reserved.
 **/

#ifndef _HAILO_VDMA_CONTROLLER_H_
#define _HAILO_VDMA_CONTROLLER_H_

#include "fw/nnc.h"
#include "ep_vdma_struct.h"
#include <pthread.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HAILO_POSIX_TYPED_MEMORY_NAME  "/memory/below4G/ram/below1G"

/* ====================================================================
 * hailo_vdma_controller structure and related definitions
 * ==================================================================== */
struct hailo_vdma_controller {
    struct smmu_object      *smmu_object;
    pci_bdf_t                dev_info;
    pci_devhdl_t             dev_handle;
    struct hailo_vdma_engine engine;
    struct hailo_device     *device;

    intrspin_t               interrupts_lock;

    pthread_cond_t           channels_wait_cv;
    pthread_mutex_t          channels_wait_mutex;

    void                    *ocb_ptr;
};

struct hailo_vdma_controller *hailo_vdma_ctrl_create(void);
void hailo_vdma_ctrl_free(struct hailo_vdma_controller *ctrl);

bool hailo_vdma_ctrl_init(struct hailo_vdma_controller *ctrl,
                          pci_bdf_t dev_info,
                          pci_devhdl_t dev_handle,
                          struct hailo_device *device);

int hailo_vdma_ctrl_ioctl_impl(struct hailo_vdma_controller *ctrl,
                                struct hailo_vdma_context *context,
                                resmgr_context_t *ctp,
                                io_devctl_t *msg,
                                iofunc_attr_t *attr);

void hailo_vdma_ctrl_context_init(struct hailo_vdma_context *ctx,
                                  void *vdma_context_id);

void hailo_vdma_ctrl_context_destroy(struct hailo_vdma_controller *ctrl,
                                     struct hailo_vdma_context *ctx);

void hailo_vdma_ctrl_irq_handler(struct hailo_vdma_controller *ctrl,
                                 uint32_t channels_bitmap);

int hailo_vdma_ctrl_desc_list_mmap(struct hailo_vdma_controller *ctrl,
                                   struct hailo_vdma_context *context,
                                   resmgr_context_t *ctp,
                                   io_devctl_t *msg);

#ifdef __cplusplus
}
#endif

#endif /* _HAILO_VDMA_CONTROLLER_H_ */

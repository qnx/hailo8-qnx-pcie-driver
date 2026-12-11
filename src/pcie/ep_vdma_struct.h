// SPDX-License-Identifier: GPL-2.0
/**
 * Copyright (c) 2026 BlackBerry Limited. All rights reserved.
 **/

#ifndef _HAILO_VDMA_STRUCTURES_H_
#define _HAILO_VDMA_STRUCTURES_H_

#include "ep_vdma.h"
#include "qnx/qnx_utils.h"

#include <smmu.h>
#include <pci/pci.h>
#include <qnx/qnx_sg_ops.h>
#ifdef __cplusplus
extern "C" {
#endif

/* ====================================================================
 * Notification wait entry
 * ==================================================================== */
struct hailo_notification_wait {
    void                    *context_id;
    hailo_completion_t       notification_completion;
    bool                     is_disabled;
    struct hailo_notification_wait *next;   /* intrusive singly-linked list */
};

/* ====================================================================
 * VDMA mapped user buffer
 * ==================================================================== */
struct hailo_vdma_buffer {
    void                            *driver_virtual_address;
    size_t                           handle;
    uint32_t                         size;
    enum hailo_dma_data_direction    data_direction;
    shm_handle_t                     shared_memory_handle;
    struct sg_table                  sg_table;
    struct hailo_vdma_buffer        *next;  /* intrusive list */
};

/* ====================================================================
 * Descriptor list buffer
 * ==================================================================== */
struct hailo_descriptors_list_buffer {
    uintptr_t                               handle;
    void                                   *unaligned_driver_address;
    uint64_t                                physical_address;
    dma_addr_t                              dma_addr;
    uint32_t                                buffer_size;
    struct hailo_vdma_descriptors_list      desc_list;
    struct hailo_descriptors_list_buffer    *next;  /* intrusive list */
};

/* ====================================================================
 * Per-client VDMA context
 * ==================================================================== */
struct hailo_vdma_context {
    volatile int   last_vdma_user_buffer_handle;
    void          *vdma_context_id;
    volatile int   last_vdma_handle;

    struct hailo_vdma_buffer                *mapped_user_buffer_list;   /* head */
    struct hailo_descriptors_list_buffer    *descriptors_buffer_list;   /* head */

    struct hailo_vdma_context              *next;  /* intrusive list */
};

/* ====================================================================
 * Intrusive-list helpers
 * ==================================================================== */

#define HAILO_SLIST_PUSH_FRONT(head_ptr, node_ptr) do { \
    (node_ptr)->next = *(head_ptr);                      \
    *(head_ptr) = (node_ptr);                            \
} while (0)

#define HAILO_SLIST_REMOVE(head_ptr, node_ptr, type) do {   \
    type **_pp = (head_ptr);                                 \
    while (*_pp) {                                           \
        if (*_pp == (node_ptr)) {                            \
            *_pp = (node_ptr)->next;                         \
            (node_ptr)->next = NULL;                         \
            break;                                           \
        }                                                    \
        _pp = &(*_pp)->next;                                 \
    }                                                        \
} while (0)

#define HAILO_SLIST_FIND(head, field, value, out_ptr) do { \
    (out_ptr) = NULL;                                       \
    for (__typeof__(head) _n = (head); _n; _n = _n->next) { \
        if (_n->field == (value)) {                          \
            (out_ptr) = _n;                                  \
            break;                                           \
        }                                                    \
    }                                                        \
} while (0)

#ifdef __cplusplus
}
#endif

#endif /* _HAILO_VDMA_STRUCTURES_H_ */

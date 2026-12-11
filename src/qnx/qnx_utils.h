// SPDX-License-Identifier: GPL-2.0
/**
 * Copyright (c) 2019-2022 Hailo Technologies Ltd. All rights reserved.
 * Copyright (c) 2026 BlackBerry Limited. All rights reserved.
 **/

#ifndef _HAILO_QNX_UTILS_H_
#define _HAILO_QNX_UTILS_H_

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>
#include <time.h>
#include <errno.h>

/* Local / QNX includes */
#include <qnx/qnx_bit_ops.h>
#include "qnx_monitor.h"

/* -------- Utility Macros -------- */
#define HAILO_MAX(a, b) (((a) > (b)) ? (a) : (b))

#ifndef DIV_ROUND_UP
#define DIV_ROUND_UP(n,d) (((n) + (d) - 1) / (d))
#endif

#define hailo_clear_bit(bit, pval)    { *(pval) &= ~(1 << (bit)); }
#define hailo_test_bit(pos, var_addr) ((*var_addr) & (1 << (pos)))

/* -------- Logger macros (replaces C++ LOGGER__ macros) -------- */
#define LOGGER__TRACE(...)     hailo_log(SLOG2_DEBUG2, __VA_ARGS__)
#define LOGGER__DEBUG(...)     hailo_log(SLOG2_DEBUG1, __VA_ARGS__)
#define LOGGER__INFO(...)      hailo_log(SLOG2_INFO, __VA_ARGS__)
#define LOGGER__WARN(...)      hailo_log(SLOG2_WARNING, __VA_ARGS__)
#define LOGGER__ERROR(...)     hailo_log(SLOG2_ERROR, __VA_ARGS__)
#define LOGGER__CRITICAL(...)  hailo_log(SLOG2_CRITICAL, __VA_ARGS__)

/* -------- PCI capability IDs -------- */
#define PCI_EXPRESS_CAP_ID          (0x10)
#define MSI_CAP_ID                  (0x5)

#define PCI_EXP_DEVCTL_READRQ          0x7000
#define PCI_EXP_DEVCTL_READRQ_128B     0x0000
#define PCI_EXP_DEVCTL_READRQ_256B     0x1000

#define PCIE_LINK_STATE_L0S            BIT(0)
#define PCIE_LINK_STATE_L1             BIT(1)

/* -------- Resource-manager constants -------- */
#define FAILURE_STATUS                          (-1)
#define INVALID_RESOURCE_MANAGER_HANDLE         (-1)
#define RESOURCE_MANAGER_NUMBER_IOV_PARTS       (4)
#define RESOURCE_MANAGER_MINIMUM_BUFFER_SIZE    (2048)
#define RESOURCE_MANAGER_PERMISSIONS            (0666)
#define RESOURCE_MANAGER_NUMBER_THREADS         (50)
#define RESOURCE_MANAGER_THREAD_POOL_LO_WATER   (2)
#define RESOURCE_MANAGER_THREAD_POOL_HI_WATER   (4)
#define RESOURCE_MANAGER_THREAD_POOL_INCREMENT  (1)
#define DCMD_CODE_SHIFT_AMOUNT                  (8)
#define ISR_THREAD_WAIT_TIMEOUT_MS              (5)

#ifdef __cplusplus
extern "C" {
#endif

/* -------- Bit Math Functions -------- */
static inline bool is_powerof2(size_t v) {
    return (v & (v - 1)) == 0;
}

static inline void hailo_set_bit(int nr, uint32_t* addr) {
    uint32_t mask = BIT_MASK(nr);
    uint32_t *p = addr + BIT_WORD(nr);
    *p |= mask;
}

/* -------- File content reader -------- */
int read_file_content(uint8_t *buf, size_t *buf_size, const char *filename);

/* -------- Thread Completion Primitives -------- */
typedef struct hailo_completion {
    pthread_mutex_t mutex;
    pthread_cond_t  cv;
    bool            set;
} hailo_completion_t;

static inline void hailo_completion_init(hailo_completion_t *c)
{
    pthread_mutex_init(&c->mutex, NULL);
    pthread_cond_init(&c->cv, NULL);
    c->set = false;
}

static inline void hailo_completion_destroy(hailo_completion_t *c)
{
    pthread_cond_destroy(&c->cv);
    pthread_mutex_destroy(&c->mutex);
}

static inline void hailo_completion_complete(hailo_completion_t *c)
{
    pthread_mutex_lock(&c->mutex);
    c->set = true;
    pthread_mutex_unlock(&c->mutex);
    pthread_cond_signal(&c->cv);
}

static inline void hailo_completion_complete_all(hailo_completion_t *c)
{
    pthread_mutex_lock(&c->mutex);
    c->set = true;
    pthread_mutex_unlock(&c->mutex);
    pthread_cond_broadcast(&c->cv);
}

static inline void hailo_completion_reinit(hailo_completion_t *c)
{
    pthread_mutex_lock(&c->mutex);
    c->set = false;
    pthread_mutex_unlock(&c->mutex);
}

static inline void hailo_completion_wait(hailo_completion_t *c)
{
    pthread_mutex_lock(&c->mutex);
    while (!c->set) {
        pthread_cond_wait(&c->cv, &c->mutex);
    }
    pthread_mutex_unlock(&c->mutex);
}

/* Returns true if completed, false on timeout. */
static inline bool hailo_completion_wait_timeout(hailo_completion_t *c,
                                                 uint64_t timeout_ms)
{
    struct timespec ts;
    bool result;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec  += (time_t)(timeout_ms / 1000);
    ts.tv_nsec += (long)((timeout_ms % 1000) * 1000000);
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec  += 1;
        ts.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&c->mutex);
    while (!c->set) {
        int rc = pthread_cond_timedwait(&c->cv, &c->mutex, &ts);
        if (rc == ETIMEDOUT) {
            break;
        }
    }
    result = c->set;
    pthread_mutex_unlock(&c->mutex);
    return result;
}

#ifdef __cplusplus
}
#endif

#endif /* _HAILO_QNX_UTILS_H_ */

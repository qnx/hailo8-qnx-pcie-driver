// SPDX-License-Identifier: GPL-2.0
/**
 * Copyright (c) 2026 BlackBerry Limited. All rights reserved.
 **/

#ifndef _HAILO_QNX_LOGGER_H_
#define _HAILO_QNX_LOGGER_H_

#include <sys/slog2.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>

#define QNX_LOGGER_MAGIC (0xEA96)

#ifdef __cplusplus
extern "C" {
#endif

/* Initialise the slog2-backed logger.  Returns true on success. */
bool hailo_logger_init(void);

/* Query whether the logger initialised successfully. */
bool hailo_logger_get_init_status(void);

/* Get the slog2 buffer handle (for direct use if needed). */
slog2_buffer_t hailo_logger_get_buffer(void);

/*
 * Variadic log – severity is an SLOG2_* constant.
 * Implemented as a macro so the format string + args are forwarded
 * naturally to slog2f / fprintf with no wrapper overhead.
 */
void hailo_logger_vlog(uint8_t severity, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

#define hailo_log(severity, ...) hailo_logger_vlog(severity, __VA_ARGS__)

#ifdef __cplusplus
}
#endif

#endif /* _HAILO_QNX_LOGGER_H_ */

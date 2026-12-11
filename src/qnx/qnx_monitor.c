// SPDX-License-Identifier: GPL-2.0
/**
 * Copyright (c) 2026 BlackBerry Limited. All rights reserved.
 **/

#include "qnx_monitor.h"
#include <errno.h>
#include <stdlib.h>
#include <stdarg.h>

#define QNX_LOGGER_BUFFER_CONFIG_NAME       "Hailo Pcie QNX Logger Buffer"
#define QNX_LOGGER_BUFFER_SET_CONFIG_NAME   "QNX_LOGGER_BUFFER_SET"
#define QNX_LOGGER_BUFFER_AMOUNT_BUFFERS    (1)
#define QNX_LOGGER_BUFFER_AMOUNT_PAGES      (256)
#define QNX_LOGGER_INITIAL_VERBOSITY_LEVEL  (SLOG2_INFO)

static slog2_buffer_set_config_t s_buffer_set_config;
static slog2_buffer_t            s_buffer_handle;
static bool                      s_init_status = false;
static bool                      s_use_stderr  = false;
static bool                      s_initialised = false;

static bool init_logger(void)
{
    int err = 0;
    if (0 != (err = slog2_register(&s_buffer_set_config, &s_buffer_handle,
                                   SLOG2_ALLOC_TYPE_SHMEM))) {
        fprintf(stderr, "Error registering slog2 buffers!, Errno: %d\n", errno);
        return false;
    }

    if (0 != (err = slog2_set_verbosity(s_buffer_handle,
                                        QNX_LOGGER_INITIAL_VERBOSITY_LEVEL))) {
        fprintf(stderr, "Error setting slog2 verbosity!, Errno: %d\n", errno);
        return false;
    }

    slog2_set_default_buffer(s_buffer_handle);
    return true;
}

bool hailo_logger_init(void)
{
    if (s_initialised) {
        return s_init_status;
    }
    s_initialised = true;

    s_buffer_set_config.buffer_set_name     = QNX_LOGGER_BUFFER_SET_CONFIG_NAME;
    s_buffer_set_config.num_buffers         = QNX_LOGGER_BUFFER_AMOUNT_BUFFERS;
    s_buffer_set_config.verbosity_level     = QNX_LOGGER_INITIAL_VERBOSITY_LEVEL;
    s_buffer_set_config.buffer_config[0].buffer_name = QNX_LOGGER_BUFFER_CONFIG_NAME;
    s_buffer_set_config.buffer_config[0].num_pages   = QNX_LOGGER_BUFFER_AMOUNT_PAGES;

    s_use_stderr = (getenv("HAILO_QNX_DRIVER_LOG_STDERR") != NULL);

    if (!init_logger()) {
        s_init_status = false;
        s_use_stderr  = true; /* init failed — force stderr */
    } else {
        s_init_status = true;
    }

    return s_init_status;
}

bool hailo_logger_get_init_status(void)
{
    return s_init_status;
}

slog2_buffer_t hailo_logger_get_buffer(void)
{
    return s_buffer_handle;
}

void hailo_logger_vlog(uint8_t severity, const char *fmt, ...)
{
    va_list ap;

    if (s_init_status) {
        va_start(ap, fmt);
        vslog2f(s_buffer_handle, QNX_LOGGER_MAGIC, severity, fmt, ap);
        va_end(ap);
    }

    if (s_use_stderr) {
        va_start(ap, fmt);
        vfprintf(stderr, fmt, ap);
        va_end(ap);
    }
}

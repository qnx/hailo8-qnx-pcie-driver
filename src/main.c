// SPDX-License-Identifier: GPL-2.0
/**
 * Copyright (c) 2026 BlackBerry Limited. All rights reserved.
 **/

#include "fw/nnc.h"
#include "qnx/qnx_utils.h"
#include <sched.h>

int main(void)
{
    struct hailo_device device;

    if (!hailo_logger_init()) {
        fprintf(stderr, "Critical Error Initializing logger!!\n");
        return EXIT_FAILURE;
    }

    hailo_device_init(&device);

    /* Initialize device */
    if (!hailo_device_probe(&device)) {
        LOGGER__ERROR("Error initializing device\n");
        hailo_device_destroy(&device);
        return EXIT_FAILURE;
    }

    /* Initialize resource manager */
    {
        int err = hailo_device_init_resource_manager(&device);
        if (0 != err) {
            LOGGER__ERROR("Error initializing resource manager, Error is %d\n",
                          err);
            hailo_device_destroy(&device);
            return EXIT_FAILURE;
        }
    }

    /* Start the threads — blocks until threadpool exits */
    hailo_device_start_resource_manager_threadpool(&device);

    hailo_device_destroy(&device);
    return 0;
}

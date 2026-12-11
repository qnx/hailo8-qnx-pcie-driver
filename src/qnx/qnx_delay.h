// SPDX-License-Identifier: GPL-2.0
/**
 * Copyright (c) 2023 Hailo Technologies Ltd. All rights reserved.
 **/

#ifndef _HAILO_QNX_DELAY_H_
#define _HAILO_QNX_DELAY_H_

inline static void msleep(int milliseconds)
{
    usleep(milliseconds * 1000);
}

#endif /* _HAILO_QNX_DELAY_H_ */
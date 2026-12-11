// SPDX-License-Identifier: GPL-2.0
/**
 * Copyright (c) 2023 Hailo Technologies Ltd. All rights reserved.
 **/

#ifndef _HAILO_QNX_TIMEKEEPING_H_
#define _HAILO_QNX_TIMEKEEPING_H_

inline static uint64_t ktime_get_ns()
{
    return (ClockCycles() * 1000000000LL/ SYSPAGE_ENTRY(qtime)->cycles_per_sec);
}

#endif /* _HAILO_QNX_TIMEKEEPING_H_ */
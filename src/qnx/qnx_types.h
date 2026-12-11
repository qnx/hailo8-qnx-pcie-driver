// SPDX-License-Identifier: GPL-2.0
/**
 * Copyright (c) 2019-2022 Hailo Technologies Ltd. All rights reserved.
 **/

#ifndef _HAILO_QNX_TYPES_H_
#define _HAILO_QNX_TYPES_H_

#include <stdint.h>
#include <sys/types.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdbool.h>
#include <unistd.h>
#include <sys/syspage.h>
#include <sys/neutrino.h>
#include <inttypes.h>

// TODO: HRT-6138

#define likely(x)   __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)

// At the moment dont do anything special for QNX
typedef uint64_t u64;
typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t  u8;

// Define dma_addr_t as physical memory address for QNX
typedef uint64_t dma_addr_t;

#if !defined(INT_MAX)
#define INT_MAX 0x7FFFFFFF
#endif

#ifndef UINT_MAX
#define UINT_MAX	(~0U)
#endif

#if !defined(U32_MAX)
#define U32_MAX ((u32)~0U)
#endif

#include "../common/hailo_devctl_common.h"

#endif /* _HAILO_QNX_TYPES_H_ */
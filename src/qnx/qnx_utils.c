// SPDX-License-Identifier: GPL-2.0
/**
 * Copyright (c) 2026 BlackBerry Limited. All rights reserved.
 **/

#include "qnx_utils.h"
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>

/*
 * Reads the contents of 'filename' into 'buf'.
 * *buf_size is an in/out parameter: in = max size, out = bytes actually read.
 * Returns 0 on success, -errno on failure.
 */
int read_file_content(uint8_t *buf, size_t *buf_size, const char *filename)
{
    long file_size;
    FILE *file;

    if (NULL == buf || NULL == buf_size || NULL == filename) {
        LOGGER__ERROR("Failed opening firmware file, received bad arguments\n");
        return -EINVAL;
    }

    file = fopen(filename, "rb");
    if (NULL == file) {
        LOGGER__ERROR("Failed opening firmware file, path: %s, errno: %d\n",
                      filename, errno);
        return -errno;
    }

    if (0 != fseek(file, 0, SEEK_END)) {
        LOGGER__ERROR("Failed Seeking end of file: %s, errno: %d\n",
                      filename, errno);
        fclose(file);
        return -errno;
    }

    file_size = ftell(file);
    if (-1 == file_size) {
        LOGGER__ERROR("Failed determining size of file: %s, errno: %d\n",
                      filename, errno);
        fclose(file);
        return -errno;
    }

    if ((size_t)file_size > *buf_size) {
        LOGGER__ERROR("Failed reading file, file too large. file size: %ld, "
                      "max file size: %zu\n", file_size, *buf_size);
        fclose(file);
        return -EINVAL;
    }

    if (0 != fseek(file, 0, SEEK_SET)) {
        LOGGER__ERROR("Failed seeking beginning of file: %s, errno: %d\n",
                      filename, errno);
        fclose(file);
        return -errno;
    }

    *buf_size = fread(buf, sizeof(uint8_t), (size_t)file_size, file);
    if ((size_t)file_size != *buf_size) {
        LOGGER__ERROR("Failed reading file contents, file: %s, errno: %d\n",
                      filename, errno);
        fclose(file);
        return -errno;
    }

    if (0 != fclose(file)) {
        LOGGER__ERROR("Failed closing file: %s, errno: %d\n", filename, errno);
        return -errno;
    }

    return 0;
}

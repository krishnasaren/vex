
/* VEX Runtime — File system operations */

#include "../include/vex_rt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>

#define VEX_FS_ALIGNMENT 8u

static char *fs_path_copy(VexStr path)
{
    if (path.len != 0 && !path.ptr)
        vex_panic_null(__FILE__, __LINE__);

    if (path.len == SIZE_MAX)
        vex_panic_overflow(__FILE__, __LINE__);

    if (path.len != 0 && memchr(path.ptr, '\0', path.len) != NULL)
        return NULL;

    char *copy = (char *)vex_alloc(
        path.len + 1, VEX_FS_ALIGNMENT
    );

    if (path.len != 0)
        memcpy(copy, path.ptr, path.len);

    copy[path.len] = '\0';
    return copy;
}

VexFile vex_file_open(VexStr path, uint32_t flags)
{
    static const char *const modes[] = {
        "rb", "wb", "r+b", "ab"
    };

    if (flags >= sizeof(modes) / sizeof(modes[0]))
        return NULL;

    char *native_path = fs_path_copy(path);

    if (!native_path)
        return NULL;

    FILE *file = fopen(native_path, modes[flags]);

    vex_free(
        native_path, path.len + 1, VEX_FS_ALIGNMENT
    );

    return (VexFile)file;
}

bool vex_file_valid(VexFile file)
{
    return file != NULL;
}

int64_t vex_file_read(VexFile file, uint8_t *buffer, size_t length)
{
    if (!file || (length != 0 && !buffer))
        return -1;

    if (length > (size_t)INT64_MAX)
        return -1;

    size_t count = fread(buffer, 1, length, (FILE *)file);

    if (count == 0 && ferror((FILE *)file))
        return -1;

    return (int64_t)count;
}

int64_t vex_file_write(
    VexFile file,
    const uint8_t *buffer,
    size_t length
)
{
    if (!file || (length != 0 && !buffer))
        return -1;

    if (length > (size_t)INT64_MAX)
        return -1;

    size_t count = fwrite(buffer, 1, length, (FILE *)file);

    if (count == 0 && length != 0 && ferror((FILE *)file))
        return -1;

    return (int64_t)count;
}

void vex_file_close(VexFile file)
{
    if (file)
        (void)fclose((FILE *)file);
}

bool vex_file_exists(VexStr path)
{
    char *native_path = fs_path_copy(path);

    if (!native_path)
        return false;

    FILE *file = fopen(native_path, "rb");

    vex_free(
        native_path, path.len + 1, VEX_FS_ALIGNMENT
    );

    if (!file)
        return false;

    (void)fclose(file);
    return true;
}

bool vex_file_delete(VexStr path)
{
    char *native_path = fs_path_copy(path);

    if (!native_path)
        return false;

    int result = remove(native_path);

    vex_free(
        native_path, path.len + 1, VEX_FS_ALIGNMENT
    );

    return result == 0;
}

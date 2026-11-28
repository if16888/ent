#ifndef ENT_TEST_LOG_FLUSH_OBSERVE_H
#define ENT_TEST_LOG_FLUSH_OBSERVE_H

#include <stdio.h>
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

/* Test-only observation. The caller holds ioCs. Query the actual file size
 * without seeking or flushing the writer's stdio stream. */
static inline long long iTestLogFileBytes(FILE* fp)
{
    if(fp == NULL)
    {
        return -1;
    }
#ifdef _WIN32
    {
        intptr_t handle = _get_osfhandle(_fileno(fp));
        LARGE_INTEGER size;
        if(handle == -1 || !GetFileSizeEx((HANDLE)handle, &size))
        {
            return -1;
        }
        return (long long)size.QuadPart;
    }
#else
    {
        struct stat info;
        if(fstat(fileno(fp), &info) != 0)
        {
            return -1;
        }
        return (long long)info.st_size;
    }
#endif
}

#endif

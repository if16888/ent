#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <Windows.h>
#include <direct.h>
#include <io.h>
#else
#include <pthread.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include "ent_log.h"
#include "ient_log.h"
#include "ient_comm.h"
#include "ient_runtime.h"
#include "log_flush_observe.h"
#include "../example/log_ctx_close.h"

/* Private test hook: not part of the installed public API. */
extern MSG_ID_T ENT_LogTestBuildFileName(char*, size_t, const char*, const char*, const char*);

/* The log implementation is now split across core/writer/options/compat sources. */

ENT_CTX gEntCtx;

ENT_CTX* iENT_RuntimeActiveCtx(void)
{
    return &gEntCtx;
}

typedef struct TEST_BAD_LOG_CTX
{
    unsigned int tag;
    int isInit;
} TEST_BAD_LOG_CTX;

static int expect_true(int condition, const char* message)
{
    if(!condition)
    {
        fprintf(stderr, "%s\n", message);
        return 1;
    }

    return 0;
}

static int path_exists(const char* path)
{
#ifdef _WIN32
    DWORD attrs = GetFileAttributesA(path);
    return attrs != INVALID_FILE_ATTRIBUTES;
#else
    return access(path, F_OK) == 0;
#endif
}

static int file_contains(const char* path, const char* needle)
{
    FILE* fp = ENT_FOpen(path, "r");
    char buffer[2048];
    size_t bytesRead = 0;

    if(fp == NULL)
    {
        return 0;
    }

    memset(buffer, 0, sizeof(buffer));
    bytesRead = fread(buffer, 1, sizeof(buffer) - 1, fp);
    fclose(fp);

    return bytesRead > 0 && strstr(buffer, needle) != NULL;
}

static void remove_dir_contents(const char* path)
{
#ifdef _WIN32
    WIN32_FIND_DATAA findData;
    HANDLE findHandle = INVALID_HANDLE_VALUE;
    char pattern[512];
    char child[512];

    snprintf(pattern, sizeof(pattern), "%s\\*", path);
    findHandle = FindFirstFileA(pattern, &findData);
    if(findHandle == INVALID_HANDLE_VALUE)
    {
        RemoveDirectoryA(path);
        return;
    }

    do
    {
        if(strcmp(findData.cFileName, ".") == 0 || strcmp(findData.cFileName, "..") == 0)
        {
            continue;
        }
        snprintf(child, sizeof(child), "%s\\%s", path, findData.cFileName);
        if(findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            remove_dir_contents(child);
        }
        else
        {
            DeleteFileA(child);
        }
    } while(FindNextFileA(findHandle, &findData));

    FindClose(findHandle);
    RemoveDirectoryA(path);
#else
    DIR* dir = opendir(path);
    struct dirent* entry = NULL;
    char child[512];

    if(dir == NULL)
    {
        return;
    }

    while((entry = readdir(dir)) != NULL)
    {
        if(strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
        {
            continue;
        }

        snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        unlink(child);
    }

    closedir(dir);
    rmdir(path);
#endif
}

static int make_temp_dir(char* buffer, size_t size)
{
#ifdef _WIN32
    char tempPath[MAX_PATH];
    char tempFile[MAX_PATH];

    if(GetTempPathA(MAX_PATH, tempPath) == 0)
    {
        return -1;
    }
    if(GetTempFileNameA(tempPath, "ent", 0, tempFile) == 0)
    {
        return -1;
    }
    DeleteFileA(tempFile);
    if(CreateDirectoryA(tempFile, NULL) == 0)
    {
        return -1;
    }

    if(strlen(tempFile) + 1 > size)
    {
        remove_dir_contents(tempFile);
        return -1;
    }
    snprintf(buffer, size, "%s", tempFile);
    return 0;
#else
    const char* templateStr = "/tmp/ent_log_test_XXXXXX";
    if(size < strlen(templateStr) + 1)
    {
        return -1;
    }

    snprintf(buffer, size, "%s", templateStr);
    return mkdtemp(buffer) == NULL ? -1 : 0;
#endif
}

typedef struct TEST_EVENT_TAG
{
#ifdef _WIN32
    HANDLE event;
#else
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    int signaled;
#endif
} TEST_EVENT;

static int test_event_init(TEST_EVENT* e)
{
#ifdef _WIN32
    e->event = CreateEventA(NULL, TRUE, FALSE, NULL);
    return e->event == NULL ? -1 : 0;
#else
    if(pthread_mutex_init(&e->mutex, NULL) != 0)
    {
        return -1;
    }
    if(pthread_cond_init(&e->cond, NULL) != 0)
    {
        pthread_mutex_destroy(&e->mutex);
        return -1;
    }
    e->signaled = 0;
    return 0;
#endif
}

static void test_event_signal(TEST_EVENT* e)
{
#ifdef _WIN32
    SetEvent(e->event);
#else
    pthread_mutex_lock(&e->mutex);
    e->signaled = 1;
    pthread_cond_broadcast(&e->cond);
    pthread_mutex_unlock(&e->mutex);
#endif
}

static int test_event_wait(TEST_EVENT* e, int timeoutMs)
{
#ifdef _WIN32
    DWORD rc = WaitForSingleObject(e->event, timeoutMs < 0 ? INFINITE : (DWORD)timeoutMs);
    return rc == WAIT_OBJECT_0 ? 0 : -1;
#else
    int rc = 0;
    struct timespec ts;
    struct timeval tv;
    if(timeoutMs < 0)
    {
        pthread_mutex_lock(&e->mutex);
        while(!e->signaled)
        {
            pthread_cond_wait(&e->cond, &e->mutex);
        }
        pthread_mutex_unlock(&e->mutex);
        return 0;
    }
    gettimeofday(&tv, NULL);
    ts.tv_sec = tv.tv_sec + timeoutMs / 1000;
    ts.tv_nsec = (tv.tv_usec * 1000) + (timeoutMs % 1000) * 1000000L;
    if(ts.tv_nsec >= 1000000000L)
    {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&e->mutex);
    while(!e->signaled)
    {
        rc = pthread_cond_timedwait(&e->cond, &e->mutex, &ts);
        if(rc == ETIMEDOUT)
        {
            pthread_mutex_unlock(&e->mutex);
            return -1;
        }
    }
    pthread_mutex_unlock(&e->mutex);
    return 0;
#endif
}

static void test_event_destroy(TEST_EVENT* e)
{
#ifdef _WIN32
    if(e->event != NULL)
    {
        CloseHandle(e->event);
        e->event = NULL;
    }
#else
    pthread_cond_destroy(&e->cond);
    pthread_mutex_destroy(&e->mutex);
#endif
}

static void test_sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

static void format_log_file_path(char* buffer, size_t size, const char* dir, const char* moduleName)
{
    time_t now = time(NULL);
    struct tm nowTm;

#ifdef _WIN32
    localtime_s(&nowTm, &now);
#else
    localtime_r(&now, &nowTm);
#endif

    snprintf(buffer,
             size,
             "%s%c%s_%04d%02d%02d.log",
             dir,
             ENT_FILE_SEP[0],
             moduleName,
             nowTm.tm_year + 1900,
             nowTm.tm_mon + 1,
             nowTm.tm_mday);
}

#ifndef _WIN32
typedef struct TEST_LOG_RACE_CTX
{
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    ENT_LOG logHandle;
    int writerReady;
    int writerRelease;
    int writerAboutToLog;
    int writerDone;
} TEST_LOG_RACE_CTX;

static void race_ctx_reset(TEST_LOG_RACE_CTX* ctx)
{
    ctx->writerReady = 0;
    ctx->writerRelease = 0;
    ctx->writerAboutToLog = 0;
    ctx->writerDone = 0;
}

static void make_deadline(struct timespec* deadline, int timeout_ms)
{
    struct timeval now;

    gettimeofday(&now, NULL);
    deadline->tv_sec = now.tv_sec + timeout_ms / 1000;
    deadline->tv_nsec = now.tv_usec * 1000 + (timeout_ms % 1000) * 1000000L;
    if(deadline->tv_nsec >= 1000000000L)
    {
        deadline->tv_sec++;
        deadline->tv_nsec -= 1000000000L;
    }
}

static int wait_for_flag(TEST_LOG_RACE_CTX* ctx, int* flag, int expected, int timeout_ms)
{
    struct timespec deadline;
    int rc = 0;

    make_deadline(&deadline, timeout_ms);
    if(pthread_mutex_lock(&ctx->mutex) != 0)
    {
        return 1;
    }

    while(*flag != expected)
    {
        rc = pthread_cond_timedwait(&ctx->cond, &ctx->mutex, &deadline);
        if(rc == ETIMEDOUT)
        {
            break;
        }
        if(rc != 0)
        {
            pthread_mutex_unlock(&ctx->mutex);
            return 1;
        }
    }

    rc = (*flag == expected) ? 0 : 1;
    pthread_mutex_unlock(&ctx->mutex);
    return rc;
}

static void set_flag_and_wake(int* flag, TEST_LOG_RACE_CTX* ctx, int value)
{
    *flag = value;
    pthread_cond_broadcast(&ctx->cond);
}

static void* controlled_log_writer(void* data)
{
    TEST_LOG_RACE_CTX* ctx = (TEST_LOG_RACE_CTX*)data;
    char payload[32768];
    size_t i = 0;

    for(i = 0; i + 1 < sizeof(payload); ++i)
    {
        payload[i] = 'A';
    }
    payload[sizeof(payload) - 1] = '\0';

    pthread_mutex_lock(&ctx->mutex);
    set_flag_and_wake(&ctx->writerReady, ctx, 1);
    while(!ctx->writerRelease)
    {
        pthread_cond_wait(&ctx->cond, &ctx->mutex);
    }
    set_flag_and_wake(&ctx->writerAboutToLog, ctx, 1);
    pthread_mutex_unlock(&ctx->mutex);

    ENT_LogPrint(ctx->logHandle, "%s race write\n", payload);

    pthread_mutex_lock(&ctx->mutex);
    set_flag_and_wake(&ctx->writerDone, ctx, 1);
    pthread_mutex_unlock(&ctx->mutex);

    return NULL;
}
#endif

static int test_log_rejects_uninitialized_calls(void)
{
    ENT_LOG logHandle = (ENT_LOG)(uintptr_t)1;
    ENT_LOG_LEV_E level = LOG_LEV_DEBUG_E;

    if(expect_true(ENT_LogInitHandle(&logHandle, "NoInit", ".") == ENT_LOG_NOT_INITIALIZED && logHandle == NULL,
                   "ENT_LogInitHandle should reject use before ENT_LogInit") != 0)
    {
        return 1;
    }

    if(expect_true(ENT_LogSetOption(NULL, ENT_LOG_LEVEL_E, &level) == ENT_LOG_NOT_INITIALIZED,
                   "ENT_LogSetOption should reject use before ENT_LogInit") != 0)
    {
        return 1;
    }

    return expect_true(ENT_LogCloseHandle(NULL) == ENT_LOG_NOT_INITIALIZED,
                       "ENT_LogCloseHandle should reject use before ENT_LogInit");
}

static int test_log_close_service_boundaries(void)
{
    int serviceOpen = 0;
    int defaultOpen = 0;
    int rc = 1;

    if(expect_true(ENT_LogClose() == ENT_LOG_NOT_INITIALIZED,
                   "ENT_LogClose should reject close before ENT_LogInit") != 0)
    {
        return 1;
    }

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should initialize for service boundary checks") != 0)
    {
        return 1;
    }
    serviceOpen = 1;

    if(expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                   "ENT_LogClose should close an initialized service without handles") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 0;

    if(expect_true(ENT_LogClose() == ENT_LOG_NOT_INITIALIZED,
                   "repeated ENT_LogClose should report not initialized") != 0)
    {
        return 1;
    }

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should reinitialize for default live-handle checks") != 0)
    {
        return 1;
    }
    serviceOpen = 1;

    if(expect_true(ENT_LogInitHandle(NULL, "DefaultLiveModule", ".") == ENT_SYS_NORMAL,
                   "ENT_LogInitHandle should create the default handle") != 0)
    {
        goto cleanup;
    }
    defaultOpen = 1;

    if(expect_true(ENT_LogClose() == ENT_LOG_IN_USE,
                   "ENT_LogClose should reject service close while default handle is live") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCloseHandle(NULL) == ENT_SYS_NORMAL,
                   "ENT_LogCloseHandle should close the default handle") != 0)
    {
        goto cleanup;
    }
    defaultOpen = 0;

    if(expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                   "ENT_LogClose should succeed after default handle closes") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 0;
    rc = 0;

cleanup:
    if(defaultOpen)
    {
        ENT_LogCloseHandle(NULL);
    }
    if(serviceOpen)
    {
        ENT_LogClose();
    }
    return rc;
}

static int test_log_close_error_reports_completed_disposition(void)
{
    char dirPath[512];
    ENT_LOG logHandle = NULL;
    bool closed = false;
    int serviceOpen = 0;
    MSG_ID_T closeSts = ENT_SYS_NORMAL;
    int rc = 1;

    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        return expect_true(0, "temporary log directory should be created for close disposition test");
    }

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should initialize for close disposition test") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 1;

    if(expect_true(ENT_LogInitHandle(&logHandle, "CloseDisposition", dirPath) == ENT_SYS_NORMAL,
                   "ENT_LogInitHandle should create a handle for close disposition test") != 0)
    {
        goto cleanup;
    }

    ((ENT_LOG_CTX_INTERNAL*)logHandle)->bufferIoStatus = ENT_LOG_IO_FAILED;
    closeSts = iENT_LogCloseHandleEx(logHandle, &closed);
    if(expect_true(closeSts == ENT_LOG_IO_FAILED && closed,
                   "close should report the I/O failure and confirm that the handle was released") != 0)
    {
        if(closed)
        {
            logHandle = NULL;
        }
        goto cleanup;
    }
    logHandle = NULL;

    if(expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                   "service should close after the failed-I/O handle was released") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 0;
    rc = 0;

cleanup:
    if(logHandle != NULL)
    {
        ENT_LogCloseHandle(logHandle);
    }
    if(serviceOpen)
    {
        ENT_LogClose();
    }
    remove_dir_contents(dirPath);
    return rc;
}

static int test_explicit_context_isolated_from_default(void)
{
    ENT_LOG_CTX ctx = NULL;
    ENT_LOG privateLog = NULL;
    ENT_LOG_LEV_E level = LOG_LEV_INFO_E;
    ENT_LOG_BUFFER_STATS_T bufferStats;

    if(expect_true(ENT_LogInit() == 0, "ENT_LogInit should initialize before explicit-context testing") != 0)
    {
        return 1;
    }

    if(expect_true(ENT_LogInitHandle(NULL, "DefaultCtxModule", ".") == 0,
                   "ENT_LogInitHandle should initialize the default log handle") != 0)
    {
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogSetOption(NULL, ENT_LOG_LEVEL_E, &level) == 0,
                   "ENT_LogSetOption should adjust the default log level") != 0)
    {
        ENT_LogCloseHandle(NULL);
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogCtxInit(&ctx) == 0,
                   "ENT_LogCtxInit should create an explicit context") != 0)
    {
        ENT_LogCloseHandle(NULL);
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogCtxInitHandle(ctx, &privateLog, "CtxModule", ".") == 0,
                   "ENT_LogCtxInitHandle should create a private log handle") != 0)
    {
        ENT_LogCtxClose(ctx);
        ENT_LogCloseHandle(NULL);
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogCtxSetOption(ctx, privateLog, ENT_LOG_LEVEL_E, &level) == 0,
                   "ENT_LogCtxSetOption should accept per-context options") != 0)
    {
        ENT_LogCtxCloseHandle(ctx, privateLog);
        ENT_LogCtxClose(ctx);
        ENT_LogCloseHandle(NULL);
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogCtxGetBufferStats(ctx, privateLog, &bufferStats) == ENT_SYS_NORMAL &&
                   bufferStats.queuedBytes == 0 &&
                   bufferStats.limitBytes == ENT_LOG_DEFAULT_BUFFER_LIMIT_BYTES &&
                   bufferStats.rejectedMessages == 0,
                   "context stats should report the default bounded queue state") != 0)
    {
        ENT_LogCtxCloseHandle(ctx, privateLog);
        ENT_LogCtxClose(ctx);
        ENT_LogCloseHandle(NULL);
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogCtxPrint(ctx, privateLog, "explicit context message\n") == 0,
                   "ENT_LogCtxPrint should write through the private context") != 0)
    {
        ENT_LogCtxCloseHandle(ctx, privateLog);
        ENT_LogCtxClose(ctx);
        ENT_LogCloseHandle(NULL);
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogCtxCloseHandle(ctx, privateLog) == 0,
                   "ENT_LogCtxCloseHandle should close the private handle") != 0)
    {
        ENT_LogCtxClose(ctx);
        ENT_LogCloseHandle(NULL);
        ENT_LogClose();
        return 1;
    }

    privateLog = NULL;

    if(expect_true(ENT_LogPrint(NULL, "default path still works after private teardown\n") == 0,
                   "ENT_LogPrint should still work after private context teardown") != 0)
    {
        ENT_LogCtxClose(ctx);
        ENT_LogCloseHandle(NULL);
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogCtxClose(ctx) == 0,
                   "ENT_LogCtxClose should destroy the explicit context") != 0)
    {
        ENT_LogCloseHandle(NULL);
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogCloseHandle(NULL) == 0,
                   "ENT_LogCloseHandle should close the default log handle") != 0)
    {
        ENT_LogClose();
        return 1;
    }

    return expect_true(ENT_LogClose() == 0, "ENT_LogClose should shut down the log subsystem");
}

static int test_log_service_close_rejects_live_empty_context(void)
{
    ENT_LOG_CTX ctx = NULL;

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should initialize before empty-context close checks") != 0)
    {
        return 1;
    }
    if(expect_true(ENT_LogCtxInit(&ctx) == ENT_SYS_NORMAL,
                   "ENT_LogCtxInit should create an empty context") != 0)
    {
        ENT_LogClose();
        return 1;
    }
    if(expect_true(ENT_LogClose() == ENT_LOG_IN_USE,
                   "ENT_LogClose should reject service close while an empty context is live") != 0)
    {
        ENT_LogCtxClose(ctx);
        ENT_LogClose();
        return 1;
    }
    if(expect_true(ENT_LogCtxClose(ctx) == ENT_SYS_NORMAL,
                   "ENT_LogCtxClose should release the empty context") != 0)
    {
        ENT_LogClose();
        return 1;
    }
    return expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                       "ENT_LogClose should succeed after the empty context closes");
}

static int test_log_ctx_close_auto_closes_owned_handle(void)
{
    ENT_LOG_CTX ctx = NULL;
    ENT_LOG privateLog = NULL;
    ENT_LOG_LEV_E level = LOG_LEV_INFO_E;
    char dirPath[256];
    int serviceOpen = 0;
    int tempDirCreated = 0;
    int rc = 1;

    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        fprintf(stderr, "failed to create temp ctx-auto-close directory\n");
        return 1;
    }
    tempDirCreated = 1;

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should initialize before ctx auto-close testing") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 1;

    if(expect_true(ENT_LogCtxInit(&ctx) == ENT_SYS_NORMAL,
                   "ENT_LogCtxInit should create a context for auto-close testing") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxInitHandle(ctx, &privateLog, "CtxAutoCloseModule", dirPath) == ENT_SYS_NORMAL,
                   "ENT_LogCtxInitHandle should create a ctx-owned handle") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxSetOption(ctx, privateLog, ENT_LOG_LEVEL_E, &level) == ENT_SYS_NORMAL,
                   "ENT_LogCtxSetOption should accept a ctx-owned handle") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxPrint(ctx, privateLog, "ctx auto close message\n") == ENT_SYS_NORMAL,
                   "ENT_LogCtxPrint should write through the ctx-owned handle") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxClose(ctx) == ENT_SYS_NORMAL,
                   "ENT_LogCtxClose should auto-close a live ctx-owned handle") != 0)
    {
        goto cleanup;
    }
    ctx = NULL;
    privateLog = NULL;

    if(expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                   "ENT_LogClose should succeed after ctx auto-closes its handle") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 0;
    rc = 0;

cleanup:
    if(ctx != NULL)
    {
        ENT_LogCtxClose(ctx);
    }
    if(serviceOpen)
    {
        ENT_LogClose();
    }
    if(tempDirCreated)
    {
        remove_dir_contents(dirPath);
    }
    return rc;
}

static int test_log_ctx_rejects_wrong_handle(void)
{
    ENT_LOG_CTX ctx1 = NULL;
    ENT_LOG_CTX ctx2 = NULL;
    ENT_LOG handle1 = NULL;
    ENT_LOG handle2 = NULL;
    char dirPath[256];
    int serviceOpen = 0;
    int tempDirCreated = 0;
    int rc = 1;

    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        fprintf(stderr, "failed to create temp ctx-wrong-handle directory\n");
        return 1;
    }
    tempDirCreated = 1;

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should initialize before ctx wrong-handle testing") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 1;

    if(expect_true(ENT_LogCtxInit(&ctx1) == ENT_SYS_NORMAL,
                   "ENT_LogCtxInit should create ctx1") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxInit(&ctx2) == ENT_SYS_NORMAL,
                   "ENT_LogCtxInit should create ctx2") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxInitHandle(ctx1, &handle1, "CtxWrongHandleModule", dirPath) == ENT_SYS_NORMAL,
                   "ENT_LogCtxInitHandle should create a handle owned by ctx1") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxInitHandle(ctx2, &handle2, "CtxWrongHandlePeerModule", dirPath) == ENT_SYS_NORMAL,
                   "ENT_LogCtxInitHandle should create a handle owned by ctx2") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxCloseHandle(ctx2, handle1) == ENT_LOG_BAD_HANDLE,
                   "ENT_LogCtxCloseHandle should reject a handle owned by another ctx") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxCloseHandle(ctx1, handle1) == ENT_SYS_NORMAL,
                   "ENT_LogCtxCloseHandle should close the handle through its owner ctx") != 0)
    {
        goto cleanup;
    }
    handle1 = NULL;

    if(expect_true(ENT_LogCtxCloseHandle(ctx2, handle2) == ENT_SYS_NORMAL,
                   "ENT_LogCtxCloseHandle should close the handle through ctx2") != 0)
    {
        goto cleanup;
    }
    handle2 = NULL;

    if(expect_true(ENT_LogCtxClose(ctx1) == ENT_SYS_NORMAL,
                   "ENT_LogCtxClose should close ctx1 after its handle is closed") != 0)
    {
        goto cleanup;
    }
    ctx1 = NULL;

    if(expect_true(ENT_LogCtxClose(ctx2) == ENT_SYS_NORMAL,
                   "ENT_LogCtxClose should close ctx2 after wrong-handle rejection") != 0)
    {
        goto cleanup;
    }
    ctx2 = NULL;

    if(expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                   "ENT_LogClose should succeed after ctx wrong-handle testing") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 0;
    rc = 0;

cleanup:
    if(ctx1 != NULL)
    {
        ENT_LogCtxClose(ctx1);
    }
    if(ctx2 != NULL)
    {
        ENT_LogCtxClose(ctx2);
    }
    if(serviceOpen)
    {
        ENT_LogClose();
    }
    if(tempDirCreated)
    {
        remove_dir_contents(dirPath);
    }
    return rc;
}

static int test_log_ctx_empty_ctx_rejects_foreign_handle_close(void)
{
    ENT_LOG_CTX ctx1 = NULL;
    ENT_LOG_CTX ctx2 = NULL;
    ENT_LOG handle1 = NULL;
    char dirPath[256];
    int serviceOpen = 0;
    int tempDirCreated = 0;
    int rc = 1;

    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        fprintf(stderr, "failed to create temp ctx-empty-foreign-close directory\n");
        return 1;
    }
    tempDirCreated = 1;

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should initialize before ctx empty-foreign-close testing") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 1;

    if(expect_true(ENT_LogCtxInit(&ctx1) == ENT_SYS_NORMAL,
                   "ENT_LogCtxInit should create ctx1") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxInit(&ctx2) == ENT_SYS_NORMAL,
                   "ENT_LogCtxInit should create empty ctx2") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxInitHandle(ctx1, &handle1, "CtxEmptyRejectModule", dirPath) == ENT_SYS_NORMAL,
                   "ENT_LogCtxInitHandle should create a handle owned by ctx1") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxCloseHandle(ctx2, handle1) == ENT_LOG_BAD_HANDLE,
                   "ENT_LogCtxCloseHandle should reject foreign handle when ctx2 owns no handle") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxCloseHandle(ctx1, handle1) == ENT_SYS_NORMAL,
                   "ENT_LogCtxCloseHandle should still close the handle through ctx1") != 0)
    {
        goto cleanup;
    }
    handle1 = NULL;

    if(expect_true(ENT_LogCtxClose(ctx1) == ENT_SYS_NORMAL,
                   "ENT_LogCtxClose should close ctx1 after its handle is closed") != 0)
    {
        goto cleanup;
    }
    ctx1 = NULL;

    if(expect_true(ENT_LogCtxClose(ctx2) == ENT_SYS_NORMAL,
                   "ENT_LogCtxClose should close empty ctx2 after rejection") != 0)
    {
        goto cleanup;
    }
    ctx2 = NULL;

    if(expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                   "ENT_LogClose should succeed after ctx empty-foreign-close testing") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 0;
    rc = 0;

cleanup:
    if(ctx1 != NULL)
    {
        ENT_LogCtxClose(ctx1);
    }
    if(ctx2 != NULL)
    {
        ENT_LogCtxClose(ctx2);
    }
    if(serviceOpen)
    {
        ENT_LogClose();
    }
    if(tempDirCreated)
    {
        remove_dir_contents(dirPath);
    }
    return rc;
}

static int test_log_ctx_empty_ctx_rejects_foreign_set_option_and_write(void)
{
    ENT_LOG_CTX ctx1 = NULL;
    ENT_LOG_CTX ctx2 = NULL;
    ENT_LOG handle1 = NULL;
    ENT_LOG_LEV_E level = LOG_LEV_DEBUG_E;
    char dirPath[256];
    int serviceOpen = 0;
    int tempDirCreated = 0;
    int rc = 1;

    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        fprintf(stderr, "failed to create temp ctx-empty-foreign-set-write directory\n");
        return 1;
    }
    tempDirCreated = 1;

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should initialize before ctx empty-foreign-set-write testing") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 1;

    if(expect_true(ENT_LogCtxInit(&ctx1) == ENT_SYS_NORMAL,
                   "ENT_LogCtxInit should create ctx1") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxInit(&ctx2) == ENT_SYS_NORMAL,
                   "ENT_LogCtxInit should create empty ctx2") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxInitHandle(ctx1, &handle1, "CtxEmptySetWriteModule", dirPath) == ENT_SYS_NORMAL,
                   "ENT_LogCtxInitHandle should create a handle owned by ctx1") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxSetOption(ctx2, handle1, ENT_LOG_LEVEL_E, &level) == ENT_LOG_BAD_HANDLE,
                   "ENT_LogCtxSetOption should reject foreign handle when ctx2 owns no handle") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxPrint(ctx2, handle1, "foreign ctx write should be rejected\n") == ENT_LOG_BAD_HANDLE,
                   "ENT_LogCtxPrint should reject foreign handle when ctx2 owns no handle") != 0)
    {
        goto cleanup;
    }

    level = LOG_LEV_INFO_E;
    if(expect_true(ENT_LogCtxSetOption(ctx1, handle1, ENT_LOG_LEVEL_E, &level) == ENT_SYS_NORMAL,
                   "ENT_LogCtxSetOption should still update the owner ctx handle") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxPrint(ctx1, handle1, "owner ctx write should still succeed\n") == ENT_SYS_NORMAL,
                   "ENT_LogCtxPrint should still write through the owner ctx") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCtxCloseHandle(ctx1, handle1) == ENT_SYS_NORMAL,
                   "ENT_LogCtxCloseHandle should close the handle through ctx1") != 0)
    {
        goto cleanup;
    }
    handle1 = NULL;

    if(expect_true(ENT_LogCtxClose(ctx1) == ENT_SYS_NORMAL,
                   "ENT_LogCtxClose should close ctx1 after its handle is closed") != 0)
    {
        goto cleanup;
    }
    ctx1 = NULL;

    if(expect_true(ENT_LogCtxClose(ctx2) == ENT_SYS_NORMAL,
                   "ENT_LogCtxClose should close empty ctx2 after set/write rejection") != 0)
    {
        goto cleanup;
    }
    ctx2 = NULL;

    if(expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                   "ENT_LogClose should succeed after ctx empty-foreign-set-write testing") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 0;
    rc = 0;

cleanup:
    if(ctx1 != NULL)
    {
        ENT_LogCtxClose(ctx1);
    }
    if(ctx2 != NULL)
    {
        ENT_LogCtxClose(ctx2);
    }
    if(serviceOpen)
    {
        ENT_LogClose();
    }
    if(tempDirCreated)
    {
        remove_dir_contents(dirPath);
    }
    return rc;
}

static int test_default_log_handle_lifecycle(void)
{
    ENT_LOG_LEV_E level = LOG_LEV_INFO_E;

    if(expect_true(ENT_LogInit() == 0, "ENT_LogInit should initialize the log subsystem") != 0)
    {
        return 1;
    }

    if(expect_true(ENT_LogInitHandle(NULL, "DefaultModule", ".") == 0,
                   "ENT_LogInitHandle should initialize the default log handle") != 0)
    {
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogInitHandle(NULL, "DefaultModule", ".") == ENT_LOG_NON_FATAL,
                   "ENT_LogInitHandle should report an already-open default handle") != 0)
    {
        ENT_LogCloseHandle(NULL);
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogSetOption(NULL, ENT_LOG_LEVEL_E, &level) == 0,
                   "ENT_LogSetOption should accept the default log handle") != 0)
    {
        ENT_LogCloseHandle(NULL);
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogCloseHandle(NULL) == 0,
                   "ENT_LogCloseHandle should close the default log handle") != 0)
    {
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogRaw(NULL, "after close\n") == ENT_LOG_BAD_HANDLE,
                   "ENT_LogRaw should reject the default handle after it is closed") != 0)
    {
        ENT_LogClose();
        return 1;
    }

    return expect_true(ENT_LogClose() == 0, "ENT_LogClose should shut down the log subsystem");
}

static int test_default_handle_close_boundaries(void)
{
    int serviceOpen = 0;
    int defaultOpen = 0;
    int rc = 1;

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should initialize before default close boundary checks") != 0)
    {
        return 1;
    }
    serviceOpen = 1;

    if(expect_true(ENT_LogInitHandle(NULL, "DefaultCloseModule", ".") == ENT_SYS_NORMAL,
                   "ENT_LogInitHandle should create the default handle for close boundary checks") != 0)
    {
        goto cleanup;
    }
    defaultOpen = 1;

    if(expect_true(ENT_LogCloseHandle(NULL) == ENT_SYS_NORMAL,
                   "ENT_LogCloseHandle should close the default handle first time") != 0)
    {
        goto cleanup;
    }
    defaultOpen = 0;

    if(expect_true(ENT_LogCloseHandle(NULL) == ENT_LOG_BAD_HANDLE,
                   "repeated ENT_LogCloseHandle(NULL) should report bad handle") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                   "ENT_LogClose should shut down after repeated default close check") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 0;
    rc = 0;

cleanup:
    if(defaultOpen)
    {
        ENT_LogCloseHandle(NULL);
    }
    if(serviceOpen)
    {
        ENT_LogClose();
    }
    return rc;
}

static int test_log_service_close_rejects_live_handle(void)
{
    ENT_LOG logHandle = NULL;

    if(expect_true(ENT_LogInit() == 0, "ENT_LogInit should initialize before service-close checks") != 0)
    {
        return 1;
    }
    if(expect_true(ENT_LogInitHandle(&logHandle, "SvcCloseModule", ".") == 0,
                   "ENT_LogInitHandle should create a handle for service-close checks") != 0)
    {
        ENT_LogClose();
        return 1;
    }
    if(expect_true(ENT_LogClose() == ENT_LOG_IN_USE,
                   "ENT_LogClose should reject shutdown while live handles exist") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        return 1;
    }
    if(expect_true(ENT_LogCloseHandle(logHandle) == 0,
                   "ENT_LogCloseHandle should close live handle before service close") != 0)
    {
        ENT_LogClose();
        return 1;
    }
    return expect_true(ENT_LogClose() == 0, "ENT_LogClose should succeed after all handles close");
}

typedef struct TEST_CLOSE_THREAD_CTX_TAG
{
    ENT_LOG logHandle;
    TEST_EVENT done;
    MSG_ID_T closeRc;
} TEST_CLOSE_THREAD_CTX;

typedef struct TEST_BUFFER_ENABLE_THREAD_CTX_TAG
{
    ENT_LOG logHandle;
    TEST_EVENT* start;
    const bool* enabled;
    MSG_ID_T status;
} TEST_BUFFER_ENABLE_THREAD_CTX;

#ifdef _WIN32
static DWORD WINAPI buffer_enable_thread_proc(LPVOID data)
#else
static void* buffer_enable_thread_proc(void* data)
#endif
{
    TEST_BUFFER_ENABLE_THREAD_CTX* ctx = (TEST_BUFFER_ENABLE_THREAD_CTX*)data;
    test_event_wait(ctx->start, -1);
    ctx->status = ENT_LogSetOption(ctx->logHandle, ENT_LOG_BUFFER_E, ctx->enabled);
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static int test_concurrent_buffer_enable_starts_one_worker(void)
{
    enum { THREAD_COUNT = 12 };
    ENT_LOG logHandle = NULL;
    TEST_EVENT start;
    TEST_BUFFER_ENABLE_THREAD_CTX threadCtx[THREAD_COUNT];
    bool bufferEnabled = true;
    char dirPath[256];
    int threadsStarted = 0;
    int serviceOpen = 0;
    int startEventReady = 0;
    int rc = 1;
#ifdef _WIN32
    HANDLE threads[THREAD_COUNT];
#else
    pthread_t threads[THREAD_COUNT];
#endif

    memset(threadCtx, 0, sizeof(threadCtx));
    memset(threads, 0, sizeof(threads));
    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        fprintf(stderr, "failed to create temp concurrent-buffer directory\n");
        return 1;
    }
    if(test_event_init(&start) != 0)
    {
        remove_dir_contents(dirPath);
        return expect_true(0, "test_event_init should create the concurrent-buffer start gate");
    }
    startEventReady = 1;

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should initialize before concurrent buffer enable") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 1;
    if(expect_true(ENT_LogInitHandle(&logHandle, "ConcurrentBufferModule", dirPath) == ENT_SYS_NORMAL,
                   "ENT_LogInitHandle should create the concurrent-buffer test handle") != 0)
    {
        goto cleanup;
    }

    for(threadsStarted = 0; threadsStarted < THREAD_COUNT; ++threadsStarted)
    {
        threadCtx[threadsStarted].logHandle = logHandle;
        threadCtx[threadsStarted].start = &start;
        threadCtx[threadsStarted].enabled = &bufferEnabled;
#ifdef _WIN32
        threads[threadsStarted] = CreateThread(NULL, 0, buffer_enable_thread_proc, &threadCtx[threadsStarted], 0, NULL);
        if(threads[threadsStarted] == NULL)
#else
        if(pthread_create(&threads[threadsStarted], NULL, buffer_enable_thread_proc, &threadCtx[threadsStarted]) != 0)
#endif
        {
            expect_true(0, "all concurrent buffer enable threads should start");
            break;
        }
    }

    test_event_signal(&start);
    {
        int joinIdx;
        for(joinIdx = 0; joinIdx < threadsStarted; ++joinIdx)
        {
#ifdef _WIN32
            WaitForSingleObject(threads[joinIdx], INFINITE);
            CloseHandle(threads[joinIdx]);
#else
            pthread_join(threads[joinIdx], NULL);
#endif
        }
    }
    if(threadsStarted != THREAD_COUNT)
    {
        goto cleanup;
    }
    {
        int threadIdx;
        for(threadIdx = 0; threadIdx < THREAD_COUNT; ++threadIdx)
        {
            if(expect_true(threadCtx[threadIdx].status == ENT_SYS_NORMAL,
                           "concurrent buffer enable should return success for every caller") != 0)
            {
                goto cleanup;
            }
        }
    }
    if(expect_true(((ENT_LOG_CTX_INTERNAL*)logHandle)->bufferThreadStarted &&
                   ((ENT_LOG_CTX_INTERNAL*)logHandle)->bufferThreadStop == false,
                   "one buffer worker should be started and running after concurrent enable") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCloseHandle(logHandle) == ENT_SYS_NORMAL,
                   "closing the handle should join its single buffer worker") != 0)
    {
        goto cleanup;
    }
    logHandle = NULL;
    if(expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                   "ENT_LogClose should succeed after concurrent buffer enable") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 0;
    rc = 0;

cleanup:
    if(startEventReady)
    {
        test_event_signal(&start);
    }
    if(logHandle != NULL)
    {
        ENT_LogCloseHandle(logHandle);
    }
    if(serviceOpen)
    {
        ENT_LogClose();
    }
    if(startEventReady)
    {
        test_event_destroy(&start);
    }
    remove_dir_contents(dirPath);
    return rc;
}

typedef struct TEST_LOG_LEVEL_RACE_CTX_TAG
{
    ENT_LOG logHandle;
    TEST_EVENT* start;
    int iterations;
    int failed;
} TEST_LOG_LEVEL_RACE_CTX;

#ifdef _WIN32
static DWORD WINAPI set_log_level_thread_proc(LPVOID data)
#else
static void* set_log_level_thread_proc(void* data)
#endif
{
    TEST_LOG_LEVEL_RACE_CTX* ctx = (TEST_LOG_LEVEL_RACE_CTX*)data;
    int i;
    test_event_wait(ctx->start, -1);
    for(i = 0; i < ctx->iterations; ++i)
    {
        ENT_LOG_LEV_E level = (i % 2 == 0) ? LOG_LEV_INFO_E : LOG_LEV_DEBUG_E;
        if(ENT_LogSetOption(ctx->logHandle, ENT_LOG_LEVEL_E, &level) != ENT_SYS_NORMAL)
        {
            ctx->failed = 1;
            break;
        }
    }
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

#ifdef _WIN32
static DWORD WINAPI write_while_setting_log_level_thread_proc(LPVOID data)
#else
static void* write_while_setting_log_level_thread_proc(void* data)
#endif
{
    TEST_LOG_LEVEL_RACE_CTX* ctx = (TEST_LOG_LEVEL_RACE_CTX*)data;
    int i;
    test_event_wait(ctx->start, -1);
    for(i = 0; i < ctx->iterations; ++i)
    {
        MSG_ID_T status = ENT_LogPrint(ctx->logHandle, "level-race-%d\n", i);
        if(status < 0)
        {
            ctx->failed = 1;
            break;
        }
    }
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static int test_log_level_updates_are_safe_during_writes(void)
{
    ENT_LOG logHandle = NULL;
    TEST_EVENT start;
    TEST_LOG_LEVEL_RACE_CTX setterCtx;
    TEST_LOG_LEVEL_RACE_CTX writerCtx;
    ENT_LOG_LEV_E initialLevel = LOG_LEV_INFO_E;
    char dirPath[256];
    int serviceOpen = 0;
    int startEventReady = 0;
    int setterStarted = 0;
    int writerStarted = 0;
    int rc = 1;
#ifdef _WIN32
    HANDLE setterThread = NULL;
    HANDLE writerThread = NULL;
#else
    pthread_t setterThread;
    pthread_t writerThread;
#endif

    memset(&setterCtx, 0, sizeof(setterCtx));
    memset(&writerCtx, 0, sizeof(writerCtx));
    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        fprintf(stderr, "failed to create temp log-level race directory\n");
        return 1;
    }
    if(test_event_init(&start) != 0)
    {
        remove_dir_contents(dirPath);
        return expect_true(0, "test_event_init should create the log-level race start gate");
    }
    startEventReady = 1;

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should initialize before concurrent log-level checks") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 1;
    if(expect_true(ENT_LogInitHandle(&logHandle, "LogLevelRaceModule", dirPath) == ENT_SYS_NORMAL,
                   "ENT_LogInitHandle should create the log-level race handle") != 0 ||
       expect_true(ENT_LogSetOption(logHandle, ENT_LOG_LEVEL_E, &initialLevel) == ENT_SYS_NORMAL,
                   "ENT_LogSetOption should enable INFO writes for the log-level race") != 0)
    {
        goto cleanup;
    }

    setterCtx.logHandle = logHandle;
    setterCtx.start = &start;
    setterCtx.iterations = 1000;
    writerCtx.logHandle = logHandle;
    writerCtx.start = &start;
    writerCtx.iterations = 1000;
#ifdef _WIN32
    setterThread = CreateThread(NULL, 0, set_log_level_thread_proc, &setterCtx, 0, NULL);
    setterStarted = setterThread != NULL;
#else
    setterStarted = pthread_create(&setterThread, NULL, set_log_level_thread_proc, &setterCtx) == 0;
#endif
    if(!setterStarted)
    {
        expect_true(0, "log-level setter thread should start");
        goto cleanup;
    }
#ifdef _WIN32
    writerThread = CreateThread(NULL, 0, write_while_setting_log_level_thread_proc, &writerCtx, 0, NULL);
    writerStarted = writerThread != NULL;
#else
    writerStarted = pthread_create(&writerThread, NULL, write_while_setting_log_level_thread_proc, &writerCtx) == 0;
#endif
    if(!writerStarted)
    {
        expect_true(0, "log writer thread should start during log-level updates");
        goto cleanup;
    }

    test_event_signal(&start);
#ifdef _WIN32
    WaitForSingleObject(setterThread, INFINITE);
    WaitForSingleObject(writerThread, INFINITE);
    CloseHandle(setterThread);
    CloseHandle(writerThread);
    setterThread = NULL;
    writerThread = NULL;
#else
    pthread_join(setterThread, NULL);
    pthread_join(writerThread, NULL);
#endif
    setterStarted = 0;
    writerStarted = 0;

    if(expect_true(!setterCtx.failed && !writerCtx.failed,
                   "concurrent log-level changes and writes should both succeed") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCloseHandle(logHandle) == ENT_SYS_NORMAL,
                   "ENT_LogCloseHandle should close the log-level race handle") != 0)
    {
        goto cleanup;
    }
    logHandle = NULL;
    if(expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                   "ENT_LogClose should succeed after concurrent log-level checks") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 0;
    rc = 0;

cleanup:
    if(startEventReady)
    {
        test_event_signal(&start);
    }
    if(setterStarted)
    {
#ifdef _WIN32
        WaitForSingleObject(setterThread, INFINITE);
        CloseHandle(setterThread);
#else
        pthread_join(setterThread, NULL);
#endif
    }
    if(writerStarted)
    {
#ifdef _WIN32
        WaitForSingleObject(writerThread, INFINITE);
        CloseHandle(writerThread);
#else
        pthread_join(writerThread, NULL);
#endif
    }
    if(logHandle != NULL)
    {
        ENT_LogCloseHandle(logHandle);
    }
    if(serviceOpen)
    {
        ENT_LogClose();
    }
    if(startEventReady)
    {
        test_event_destroy(&start);
    }
    remove_dir_contents(dirPath);
    return rc;
}

#ifdef _WIN32
static DWORD WINAPI close_handle_thread_proc(LPVOID data)
#else
static void* close_handle_thread_proc(void* data)
#endif
{
    TEST_CLOSE_THREAD_CTX* ctx = (TEST_CLOSE_THREAD_CTX*)data;
    ctx->closeRc = ENT_LogCloseHandle(ctx->logHandle);
    test_event_signal(&ctx->done);
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static int test_log_close_handle_blocks_until_active_writer_released(void)
{
    ENT_LOG logHandle = NULL;
    ENT_LOG_CTX_INTERNAL* writerCtx = NULL;
    TEST_CLOSE_THREAD_CTX closeCtx;
    ENT_LOG_LEV_E level = LOG_LEV_INFO_E;
    MSG_ID_T sts = 0;
    int rc = 1;
#ifdef _WIN32
    HANDLE th = NULL;
#else
    pthread_t th;
#endif

    memset(&closeCtx, 0, sizeof(closeCtx));

    if(expect_true(ENT_LogInit() == 0, "ENT_LogInit should initialize before close/writer race checks") != 0)
    {
        return 1;
    }
    if(expect_true(ENT_LogInitHandle(&logHandle, "CloseWaitModule", ".") == 0,
                   "ENT_LogInitHandle should create handle for close/writer race checks") != 0)
    {
        ENT_LogClose();
        return 1;
    }
    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_LEVEL_E, &level) == 0,
                   "ENT_LogSetOption should set level before close/writer race checks") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        return 1;
    }
    sts = iENT_LogAcquireWriter(&writerCtx, logHandle);
    if(expect_true(sts == 0, "iENT_LogAcquireWriter should acquire active writer slot for race checks") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        return 1;
    }
    if(expect_true(test_event_init(&closeCtx.done) == 0, "test_event_init should initialize done event") != 0)
    {
        iENT_LogReleaseWriter(writerCtx);
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        return 1;
    }
    closeCtx.logHandle = logHandle;
#ifdef _WIN32
    th = CreateThread(NULL, 0, close_handle_thread_proc, &closeCtx, 0, NULL);
    if(expect_true(th != NULL, "CreateThread should start close worker") != 0)
#else
    if(expect_true(pthread_create(&th, NULL, close_handle_thread_proc, &closeCtx) == 0,
                   "pthread_create should start close worker") != 0)
#endif
    {
        test_event_destroy(&closeCtx.done);
        iENT_LogReleaseWriter(writerCtx);
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        return 1;
    }

    test_sleep_ms(50);
    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_LEVEL_E, &level) == ENT_LOG_IN_USE,
                   "ENT_LogSetOption should reject updates while handle is closing") != 0)
    {
        iENT_LogReleaseWriter(writerCtx);
        goto join_cleanup;
    }
    if(expect_true(ENT_LogPrint(logHandle, "should reject while closing\n") == ENT_LOG_IN_USE,
                   "ENT_LogPrint should reject new writes while handle is closing") != 0)
    {
        iENT_LogReleaseWriter(writerCtx);
        goto join_cleanup;
    }
    if(expect_true(ENT_LogCloseHandle(logHandle) == ENT_LOG_IN_USE,
                   "ENT_LogCloseHandle second close should report busy while closing") != 0)
    {
        iENT_LogReleaseWriter(writerCtx);
        goto join_cleanup;
    }
    if(expect_true(test_event_wait(&closeCtx.done, 100) != 0,
                   "ENT_LogCloseHandle should wait until active writer is released") != 0)
    {
        iENT_LogReleaseWriter(writerCtx);
        goto join_cleanup;
    }

    iENT_LogReleaseWriter(writerCtx);
    writerCtx = NULL;
    if(expect_true(test_event_wait(&closeCtx.done, 2000) == 0,
                   "ENT_LogCloseHandle should finish after writer release") != 0)
    {
        goto join_cleanup;
    }
    if(expect_true(closeCtx.closeRc == 0, "close worker should report successful handle close") != 0)
    {
        goto join_cleanup;
    }
    if(expect_true(ENT_LogClose() == 0, "ENT_LogClose should succeed after race-test handle closes") != 0)
    {
        goto join_cleanup;
    }
    rc = 0;

join_cleanup:
#ifdef _WIN32
    if(th != NULL)
    {
        WaitForSingleObject(th, INFINITE);
        CloseHandle(th);
    }
#else
    pthread_join(th, NULL);
#endif
    if(writerCtx != NULL)
    {
        iENT_LogReleaseWriter(writerCtx);
    }
    if(logHandle != NULL && closeCtx.closeRc != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
    }
    test_event_destroy(&closeCtx.done);
    return rc;
}

typedef struct TEST_CTX_CLOSE_THREAD_CTX_TAG
{
    ENT_LOG_CTX ctx;
    TEST_EVENT done;
    MSG_ID_T closeRc;
} TEST_CTX_CLOSE_THREAD_CTX;

#ifdef _WIN32
static DWORD WINAPI close_ctx_thread_proc(LPVOID data)
#else
static void* close_ctx_thread_proc(void* data)
#endif
{
    TEST_CTX_CLOSE_THREAD_CTX* ctx = (TEST_CTX_CLOSE_THREAD_CTX*)data;
    ctx->closeRc = ENT_LogCtxClose(ctx->ctx);
    test_event_signal(&ctx->done);
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static int test_log_ctx_close_rejects_concurrent_second_close(void)
{
    ENT_LOG_CTX ctx = NULL;
    ENT_LOG privateLog = NULL;
    ENT_LOG_CTX_INTERNAL* writerCtx = NULL;
    TEST_CTX_CLOSE_THREAD_CTX closeCtx;
    char dirPath[256];
    int serviceOpen = 0;
    int tempDirCreated = 0;
    int rc = 1;
#ifdef _WIN32
    HANDLE th = NULL;
#else
    pthread_t th;
#endif

    memset(&closeCtx, 0, sizeof(closeCtx));
    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        return 1;
    }
    tempDirCreated = 1;

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should initialize before concurrent context close testing") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 1;

    if(expect_true(ENT_LogCtxInit(&ctx) == ENT_SYS_NORMAL,
                   "ENT_LogCtxInit should create a context before concurrent close testing") != 0 ||
       expect_true(ENT_LogCtxInitHandle(ctx, &privateLog, "CtxCloseRace", dirPath) == ENT_SYS_NORMAL,
                   "ENT_LogCtxInitHandle should create a context-owned handle before concurrent close testing") != 0)
    {
        goto cleanup;
    }

    if(expect_true(iENT_LogAcquireWriter(&writerCtx, privateLog) == ENT_SYS_NORMAL,
                   "iENT_LogAcquireWriter should hold the owned handle during context close testing") != 0)
    {
        goto cleanup;
    }
    if(expect_true(test_event_init(&closeCtx.done) == 0,
                   "test_event_init should initialize the context close event") != 0)
    {
        iENT_LogReleaseWriter(writerCtx);
        writerCtx = NULL;
        goto cleanup;
    }
    closeCtx.ctx = ctx;
#ifdef _WIN32
    th = CreateThread(NULL, 0, close_ctx_thread_proc, &closeCtx, 0, NULL);
    if(expect_true(th != NULL, "CreateThread should start the context close worker") != 0)
#else
    if(expect_true(pthread_create(&th, NULL, close_ctx_thread_proc, &closeCtx) == 0,
                   "pthread_create should start the context close worker") != 0)
#endif
    {
        test_event_destroy(&closeCtx.done);
        iENT_LogReleaseWriter(writerCtx);
        writerCtx = NULL;
        goto cleanup;
    }

    test_sleep_ms(50);
    if(expect_true(ENT_LogCtxClose(ctx) == ENT_LOG_IN_USE,
                   "a second ENT_LogCtxClose should reject an already closing context") != 0)
    {
        iENT_LogReleaseWriter(writerCtx);
        writerCtx = NULL;
        goto join_cleanup;
    }

    iENT_LogReleaseWriter(writerCtx);
    writerCtx = NULL;
    if(expect_true(test_event_wait(&closeCtx.done, 2000) == 0,
                   "the first context close should finish after the writer is released") != 0 ||
       expect_true(closeCtx.closeRc == ENT_SYS_NORMAL,
                   "the first context close should report success") != 0)
    {
        goto join_cleanup;
    }
    ctx = NULL;
    privateLog = NULL;
    if(expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                   "ENT_LogClose should succeed after concurrent context close testing") != 0)
    {
        goto join_cleanup;
    }
    serviceOpen = 0;
    rc = 0;

join_cleanup:
#ifdef _WIN32
    if(th != NULL)
    {
        WaitForSingleObject(th, INFINITE);
        CloseHandle(th);
    }
#else
    pthread_join(th, NULL);
#endif
    test_event_destroy(&closeCtx.done);
    if(writerCtx != NULL)
    {
        iENT_LogReleaseWriter(writerCtx);
    }
    if(closeCtx.closeRc == ENT_SYS_NORMAL)
    {
        ctx = NULL;
        privateLog = NULL;
    }
cleanup:
    if(ctx != NULL)
    {
        ENT_LogCtxClose(ctx);
    }
    if(serviceOpen)
    {
        ENT_LogClose();
    }
    if(tempDirCreated)
    {
        remove_dir_contents(dirPath);
    }
    return rc;
}

typedef struct TEST_CTX_CLOSE_RACE_ARG_TAG
{
    ENT_LOG_CTX ctx;
    TEST_EVENT* start;
    MSG_ID_T closeRc;
} TEST_CTX_CLOSE_RACE_ARG;

#ifdef _WIN32
static DWORD WINAPI close_ctx_race_thread_proc(LPVOID data)
#else
static void* close_ctx_race_thread_proc(void* data)
#endif
{
    TEST_CTX_CLOSE_RACE_ARG* arg = (TEST_CTX_CLOSE_RACE_ARG*)data;
    test_event_wait(arg->start, -1);
    arg->closeRc = ENT_LogCtxClose(arg->ctx);
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static int test_log_ctx_close_race_after_reclamation(void)
{
    int iteration;

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should initialize before context reclamation race testing") != 0)
    {
        return 1;
    }

    for(iteration = 0; iteration < 32; iteration++)
    {
        ENT_LOG_CTX ctx = NULL;
        TEST_EVENT start;
        TEST_CTX_CLOSE_RACE_ARG args[2];
#ifdef _WIN32
        HANDLE threads[2] = {NULL, NULL};
#else
        pthread_t threads[2];
#endif
        int i;
        int normalCount = 0;
        int retryCount = 0;

        if(expect_true(ENT_LogCtxInit(&ctx) == ENT_SYS_NORMAL,
                       "ENT_LogCtxInit should create a context for reclamation race testing") != 0 ||
           expect_true(test_event_init(&start) == 0,
                       "test_event_init should initialize the reclamation race barrier") != 0)
        {
            ENT_LogClose();
            return 1;
        }
        memset(args, 0, sizeof(args));
        for(i = 0; i < 2; i++)
        {
            args[i].ctx = ctx;
            args[i].start = &start;
#ifdef _WIN32
            threads[i] = CreateThread(NULL, 0, close_ctx_race_thread_proc, &args[i], 0, NULL);
            if(threads[i] == NULL)
#else
            if(pthread_create(&threads[i], NULL, close_ctx_race_thread_proc, &args[i]) != 0)
#endif
            {
                test_event_signal(&start);
#ifdef _WIN32
                for(; i >= 0; i--) if(threads[i] != NULL) { WaitForSingleObject(threads[i], INFINITE); CloseHandle(threads[i]); }
#else
                for(; i > 0; i--) pthread_join(threads[i - 1], NULL);
#endif
                test_event_destroy(&start);
                ENT_LogClose();
                return 1;
            }
        }
        test_event_signal(&start);
#ifdef _WIN32
        for(i = 0; i < 2; i++) { WaitForSingleObject(threads[i], INFINITE); CloseHandle(threads[i]); }
#else
        for(i = 0; i < 2; i++) pthread_join(threads[i], NULL);
#endif
        test_event_destroy(&start);

        for(i = 0; i < 2; i++)
        {
            if(args[i].closeRc == ENT_SYS_NORMAL) normalCount++;
            if(args[i].closeRc == ENT_LOG_BAD_HANDLE || args[i].closeRc == ENT_LOG_IN_USE) retryCount++;
        }
        if(expect_true(normalCount == 1 && retryCount == 1,
                       "concurrent context close should reclaim once and reject the other caller") != 0)
        {
            ENT_LogClose();
            return 1;
        }
    }

    return expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                       "ENT_LogClose should succeed after context reclamation race testing");
}

static int test_log_close_rejects_invalid_handle(void)
{
    TEST_BAD_LOG_CTX badLog;

    memset(&badLog, 0, sizeof(badLog));
    badLog.tag = 0x12345678;
    badLog.isInit = 1;

    if(expect_true(ENT_LogInit() == 0, "ENT_LogInit should initialize before close-handle validation") != 0)
    {
        return 1;
    }

    if(expect_true(ENT_LogCloseHandle((ENT_LOG)&badLog) == ENT_LOG_BAD_HANDLE,
                   "ENT_LogCloseHandle should reject invalid log handles") != 0)
    {
        ENT_LogClose();
        return 1;
    }

    return expect_true(ENT_LogClose() == 0, "ENT_LogClose should succeed after invalid handle validation");
}

static int test_log_set_option_validates_arguments(void)
{
    ENT_LOG logHandle = NULL;
    ENT_LOG staleHandle = NULL;
    ENT_LOG_LEV_E level = LOG_LEV_WARN_E;
    TEST_BAD_LOG_CTX badLog;

    memset(&badLog, 0, sizeof(badLog));
    badLog.tag = 0x12345678;
    badLog.isInit = 1;

    if(expect_true(ENT_LogInit() == 0, "ENT_LogInit should initialize before option validation") != 0)
    {
        return 1;
    }

    if(expect_true(ENT_LogInitHandle(&logHandle, "OptionModule", ".") == 0,
                   "ENT_LogInitHandle should create a private log handle") != 0)
    {
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_LEVEL_E, NULL) == ENT_LOG_BAD_ARGUMENT,
                   "ENT_LogSetOption should reject a NULL option argument") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_LEVEL_E, &level) == 0,
                   "ENT_LogSetOption should accept a valid log level") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogSetOption(logHandle, (ENT_LOG_OPTIONS_E)999, &level) == ENT_LOG_BAD_ARGUMENT,
                   "ENT_LogSetOption should reject an unknown option") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        return 1;
    }

    if(expect_true(ENT_LogSetOption((ENT_LOG)&badLog, ENT_LOG_LEVEL_E, &level) == ENT_LOG_BAD_HANDLE,
                   "ENT_LogSetOption should reject an invalid log handle") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        return 1;
    }

    staleHandle = logHandle;
    if(expect_true(ENT_LogCloseHandle(logHandle) == 0, "ENT_LogCloseHandle should close the private handle") != 0)
    {
        ENT_LogClose();
        return 1;
    }
    logHandle = NULL;

    if(expect_true(ENT_LogSetOption(staleHandle, ENT_LOG_LEVEL_E, &level) == ENT_LOG_BAD_HANDLE,
                   "ENT_LogSetOption should reject a closed handle without dereferencing freed storage") != 0)
    {
        ENT_LogClose();
        return 1;
    }

    return expect_true(ENT_LogClose() == 0, "ENT_LogClose should shut down after option validation");
}

static int test_log_path_option_trims_trailing_separator_and_writes_file(void)
{
    ENT_LOG logHandle = NULL;
    char dirPath[256];
    char dirWithSlash[258];
    char logFilePath[512];
    FILE* fp = NULL;
    char buffer[512];
    size_t bytesRead = 0;

    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        fprintf(stderr, "failed to create temp log directory\n");
        return 1;
    }

    snprintf(dirWithSlash, sizeof(dirWithSlash), "%s%s", dirPath, ENT_FILE_SEP);
    format_log_file_path(logFilePath, sizeof(logFilePath), dirPath, "PathModule");

    if(expect_true(ENT_LogInit() == 0, "ENT_LogInit should initialize before path-option testing") != 0)
    {
        remove_dir_contents(dirPath);
        return 1;
    }

    if(expect_true(ENT_LogInitHandle(&logHandle, "PathModule", ".") == 0,
                   "ENT_LogInitHandle should create a log handle for path testing") != 0)
    {
        ENT_LogClose();
        remove_dir_contents(dirPath);
        return 1;
    }

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_PATH_E, dirWithSlash) == 0,
                   "ENT_LogSetOption should accept a path with a trailing separator") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        remove_dir_contents(dirPath);
        return 1;
    }

    if(expect_true(ENT_LogWarn(logHandle, "Path message %d\n", 42) == 0,
                   "ENT_LogWarn should write to the updated path") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        remove_dir_contents(dirPath);
        return 1;
    }

    if(expect_true(ENT_LogCloseHandle(logHandle) == 0, "ENT_LogCloseHandle should close the path-test handle") != 0)
    {
        ENT_LogClose();
        remove_dir_contents(dirPath);
        return 1;
    }

    if(expect_true(ENT_LogClose() == 0, "ENT_LogClose should shut down after path testing") != 0)
    {
        remove_dir_contents(dirPath);
        return 1;
    }

    if(expect_true(path_exists(logFilePath), "ENT_LogSetOption should trim the trailing separator when creating log files") != 0)
    {
        remove_dir_contents(dirPath);
        return 1;
    }

    fp = ENT_FOpen(logFilePath, "r");
    if(expect_true(fp != NULL, "The updated log path should contain a log file") != 0)
    {
        remove_dir_contents(dirPath);
        return 1;
    }

    memset(buffer, 0, sizeof(buffer));
    bytesRead = fread(buffer, 1, sizeof(buffer) - 1, fp);
    fclose(fp);

    if(expect_true(bytesRead > 0, "The generated log file should not be empty") != 0)
    {
        remove_dir_contents(dirPath);
        return 1;
    }

    if(expect_true(strstr(buffer, "Path message 42") != NULL,
                   "The generated log file should contain the emitted message") != 0)
    {
        remove_dir_contents(dirPath);
        return 1;
    }

    remove_dir_contents(dirPath);
    return 0;
}

static int test_log_level_filters_debug_messages(void)
{
    ENT_LOG logHandle = NULL;
    ENT_LOG_LEV_E level = LOG_LEV_WARN_E;
    char dirPath[256];
    char logFilePath[512];
    FILE* fp = NULL;
    char buffer[1024];
    size_t bytesRead = 0;

    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        fprintf(stderr, "failed to create temp filter directory\n");
        return 1;
    }

    format_log_file_path(logFilePath, sizeof(logFilePath), dirPath, "FilterModule");

    if(expect_true(ENT_LogInit() == 0, "ENT_LogInit should initialize before level filtering") != 0)
    {
        remove_dir_contents(dirPath);
        return 1;
    }

    if(expect_true(ENT_LogInitHandle(&logHandle, "FilterModule", dirPath) == 0,
                   "ENT_LogInitHandle should create a log handle for filtering") != 0)
    {
        ENT_LogClose();
        remove_dir_contents(dirPath);
        return 1;
    }

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_LEVEL_E, &level) == 0,
                   "ENT_LogSetOption should update the log level") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        remove_dir_contents(dirPath);
        return 1;
    }

    if(expect_true(ENT_LogDebug(logHandle, "hidden debug\n") == ENT_LOG_NON_FATAL,
                   "ENT_LogDebug should be filtered out when the level is WARN") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        remove_dir_contents(dirPath);
        return 1;
    }

    if(expect_true(ENT_LogWarn(logHandle, "visible warning\n") == 0,
                   "ENT_LogWarn should still be written at WARN level") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        remove_dir_contents(dirPath);
        return 1;
    }

    if(expect_true(ENT_LogCloseHandle(logHandle) == 0, "ENT_LogCloseHandle should close the filter handle") != 0)
    {
        ENT_LogClose();
        remove_dir_contents(dirPath);
        return 1;
    }

    if(expect_true(ENT_LogClose() == 0, "ENT_LogClose should shut down after filtering checks") != 0)
    {
        remove_dir_contents(dirPath);
        return 1;
    }

    fp = ENT_FOpen(logFilePath, "r");
    if(expect_true(fp != NULL, "The filter test log file should exist") != 0)
    {
        remove_dir_contents(dirPath);
        return 1;
    }

    memset(buffer, 0, sizeof(buffer));
    bytesRead = fread(buffer, 1, sizeof(buffer) - 1, fp);
    fclose(fp);

    if(expect_true(bytesRead > 0, "The filter test log file should contain data") != 0)
    {
        remove_dir_contents(dirPath);
        return 1;
    }

    if(expect_true(strstr(buffer, "visible warning") != NULL,
                   "WARN messages should be present in the log file") != 0)
    {
        remove_dir_contents(dirPath);
        return 1;
    }

    if(expect_true(strstr(buffer, "hidden debug") == NULL,
                   "Filtered DEBUG messages should not be present in the log file") != 0)
    {
        remove_dir_contents(dirPath);
        return 1;
    }

    remove_dir_contents(dirPath);
    return 0;
}

static int test_log_close_handle_waits_for_active_writers(void)
{
#ifdef _WIN32
    return test_log_close_handle_blocks_until_active_writer_released();
#else
    ENT_LOG logHandle = NULL;
    pthread_t writerThread;
    TEST_LOG_RACE_CTX ctx;
    ENT_LOG_LEV_E level = LOG_LEV_INFO_E;
    char dirPath[256];
    MSG_ID_T closeStatus = 0;
    int writerStarted = 0;
    int logHandleOpen = 0;
    int logInitDone = 0;
    int mutexInitDone = 0;
    int condInitDone = 0;
    int tempDirCreated = 0;
    int rc = 1;

    memset(&ctx, 0, sizeof(ctx));

    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        fprintf(stderr, "failed to create temp race directory\n");
        goto cleanup;
    }
    tempDirCreated = 1;

    if(pthread_mutex_init(&ctx.mutex, NULL) != 0)
    {
        goto cleanup;
    }
    mutexInitDone = 1;

    if(pthread_cond_init(&ctx.cond, NULL) != 0)
    {
        goto cleanup;
    }
    condInitDone = 1;

    if(expect_true(ENT_LogInit() == 0, "ENT_LogInit should initialize before close/write race test") != 0)
    {
        goto cleanup;
    }
    logInitDone = 1;

    if(expect_true(ENT_LogInitHandle(&logHandle, "RaceModule", dirPath) == 0,
                   "ENT_LogInitHandle should create a private handle for race test") != 0)
    {
        goto cleanup;
    }
    logHandleOpen = 1;

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_LEVEL_E, &level) == 0,
                   "ENT_LogSetOption should enable INFO writes for the race test") != 0)
    {
        goto cleanup;
    }

    race_ctx_reset(&ctx);
    ctx.logHandle = logHandle;

    if(expect_true(pthread_create(&writerThread, NULL, controlled_log_writer, &ctx) == 0,
                   "pthread_create should start a writer thread") != 0)
    {
        goto cleanup;
    }
    writerStarted = 1;

    if(expect_true(wait_for_flag(&ctx, &ctx.writerReady, 1, 1000) == 0,
                   "writer thread should signal readiness before close") != 0)
    {
        goto cleanup;
    }

    pthread_mutex_lock(&ctx.mutex);
    set_flag_and_wake(&ctx.writerRelease, &ctx, 1);
    pthread_mutex_unlock(&ctx.mutex);

    if(expect_true(wait_for_flag(&ctx, &ctx.writerAboutToLog, 1, 1000) == 0,
                   "writer thread should reach the log-call window before close") != 0)
    {
        goto cleanup;
    }

    closeStatus = ENT_LogCloseHandle(logHandle);
    if(expect_true(closeStatus == 0,
                   "ENT_LogCloseHandle should return success during the bounded overlap window") != 0)
    {
        goto cleanup;
    }
    logHandleOpen = 0;
    logHandle = NULL;

    if(expect_true(wait_for_flag(&ctx, &ctx.writerDone, 1, 2000) == 0,
                   "writer thread should finish after the handle closes") != 0)
    {
        goto cleanup;
    }

    if(expect_true(pthread_join(writerThread, NULL) == 0,
                   "pthread_join should join the writer thread") != 0)
    {
        goto cleanup;
    }

    writerStarted = 0;
    rc = 0;

cleanup:
    if(writerStarted)
    {
        pthread_mutex_lock(&ctx.mutex);
        ctx.writerRelease = 1;
        pthread_cond_broadcast(&ctx.cond);
        pthread_mutex_unlock(&ctx.mutex);
        pthread_join(writerThread, NULL);
    }

    if(logHandleOpen && logHandle != NULL)
    {
        ENT_LogCloseHandle(logHandle);
    }

    if(logInitDone)
    {
        ENT_LogClose();
    }

    if(condInitDone)
    {
        pthread_cond_destroy(&ctx.cond);
    }
    if(mutexInitDone)
    {
        pthread_mutex_destroy(&ctx.mutex);
    }
    if(tempDirCreated)
    {
        remove_dir_contents(dirPath);
    }
    return rc;
#endif
}

static int test_buffered_log_close_flushes_queued_messages(void)
{
    ENT_LOG logHandle = NULL;
    ENT_LOG_LEV_E level = LOG_LEV_INFO_E;
    bool buffered = true;
    char dirPath[256];
    char logFilePath[512];
    FILE* fp = NULL;
    char* buffer = NULL;
    const char* needle = "buffered line=";
    const char* cursor = NULL;
    long fileSize = 0;
    size_t bytesRead = 0;
    int occurrences = 0;
    int rc = 1;

    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        fprintf(stderr, "failed to create temp buffered directory\n");
        return 1;
    }

    format_log_file_path(logFilePath, sizeof(logFilePath), dirPath, "BufferedModule");

    if(expect_true(ENT_LogInit() == 0, "ENT_LogInit should initialize before buffered log testing") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogInitHandle(&logHandle, "BufferedModule", dirPath) == 0,
                   "ENT_LogInitHandle should create a handle for buffered log testing") != 0)
    {
        ENT_LogClose();
        goto cleanup;
    }

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_LEVEL_E, &level) == 0,
                   "ENT_LogSetOption should enable INFO writes for buffered log testing") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        goto cleanup;
    }

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_BUFFER_E, &buffered) == 0,
                   "ENT_LogSetOption should enable explicit buffered logging") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        goto cleanup;
    }

    for(int i = 0; i < 128; ++i)
    {
        if(expect_true(ENT_LogPrint(logHandle, "buffered line=%d\n", i) == 0,
                       "ENT_LogPrint should enqueue buffered writes") != 0)
        {
            ENT_LogCloseHandle(logHandle);
            ENT_LogClose();
            goto cleanup;
        }
    }

    if(expect_true(ENT_LogCloseHandle(logHandle) == 0,
                   "ENT_LogCloseHandle should flush buffered writes before closing") != 0)
    {
        ENT_LogClose();
        goto cleanup;
    }
    logHandle = NULL;

    if(expect_true(ENT_LogClose() == 0, "ENT_LogClose should shut down after buffered log testing") != 0)
    {
        goto cleanup;
    }

    fp = ENT_FOpen(logFilePath, "r");
    if(expect_true(fp != NULL, "Buffered logging should create a log file") != 0)
    {
        goto cleanup;
    }

    if(fseek(fp, 0, SEEK_END) != 0)
    {
        goto cleanup;
    }
    fileSize = ftell(fp);
    if(fileSize < 0)
    {
        goto cleanup;
    }
    if(fseek(fp, 0, SEEK_SET) != 0)
    {
        goto cleanup;
    }
    buffer = (char*)calloc((size_t)fileSize + 1, 1);
    if(buffer == NULL)
    {
        goto cleanup;
    }
    bytesRead = fread(buffer, 1, (size_t)fileSize, fp);
    fclose(fp);
    fp = NULL;

    if(expect_true(bytesRead > 0, "Buffered logging should flush queued messages on close") != 0)
    {
        goto cleanup;
    }

    cursor = buffer;
    while((cursor = strstr(cursor, needle)) != NULL)
    {
        occurrences++;
        cursor += strlen(needle);
    }

    if(expect_true(occurrences == 128,
                   "Buffered logging should flush every queued message before close") != 0)
    {
        goto cleanup;
    }

    rc = 0;

cleanup:
    if(fp != NULL)
    {
        fclose(fp);
    }
    if(buffer != NULL)
    {
        free(buffer);
    }
    if(logHandle != NULL)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
    }
    remove_dir_contents(dirPath);
    return rc;
}

static int test_buffered_log_rejects_over_capacity_and_reports_stats(void)
{
    ENT_LOG logHandle = NULL;
    ENT_LOG_LEV_E level = LOG_LEV_INFO_E;
    ENT_LOG_BUFFER_STATS_T stats;
    size_t zeroLimit = 0;
    size_t queueLimit = 1;
    bool buffered = true;
    char dirPath[256];
    int serviceOpen = 0;
    int rc = 1;

    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        fprintf(stderr, "failed to create temp bounded-log directory\n");
        return 1;
    }
    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should initialize before bounded-log test") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 1;
    if(expect_true(ENT_LogInitHandle(&logHandle, "BoundedLogModule", dirPath) == ENT_SYS_NORMAL,
                   "ENT_LogInitHandle should create a bounded-log test handle") != 0 ||
       expect_true(ENT_LogSetOption(logHandle, ENT_LOG_LEVEL_E, &level) == ENT_SYS_NORMAL,
                   "ENT_LogSetOption should enable INFO logs for bounded queue testing") != 0 ||
       expect_true(ENT_LogSetOption(logHandle, ENT_LOG_BUFFER_LIMIT_E, &zeroLimit) == ENT_LOG_BAD_ARGUMENT,
                   "ENT_LOG_BUFFER_LIMIT_E should reject a zero-byte queue limit") != 0 ||
       expect_true(ENT_LogSetOption(logHandle, ENT_LOG_BUFFER_LIMIT_E, &queueLimit) == ENT_SYS_NORMAL,
                   "ENT_LOG_BUFFER_LIMIT_E should accept a positive byte limit") != 0 ||
       expect_true(ENT_LogSetOption(logHandle, ENT_LOG_BUFFER_E, &buffered) == ENT_SYS_NORMAL,
                   "ENT_LogSetOption should start the bounded asynchronous logger") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogPrint(logHandle, "rejected by bounded queue\n") == ENT_LOG_QUEUE_FULL,
                   "a log record larger than the remaining queue budget should be rejected") != 0)
    {
        goto cleanup;
    }
    if(expect_true(ENT_LogGetBufferStats(logHandle, &stats) == ENT_SYS_NORMAL &&
                   stats.queuedBytes == 0 &&
                   stats.limitBytes == queueLimit &&
                   stats.rejectedMessages == 1,
                   "buffer stats should expose queued bytes, capacity, and rejected message count") != 0)
    {
        goto cleanup;
    }
    if(expect_true(ENT_LogCloseHandle(logHandle) == ENT_SYS_NORMAL,
                   "ENT_LogCloseHandle should stop the bounded logger") != 0)
    {
        goto cleanup;
    }
    logHandle = NULL;
    if(expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                   "ENT_LogClose should succeed after bounded-log test") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 0;
    rc = 0;

cleanup:
    if(logHandle != NULL)
    {
        ENT_LogCloseHandle(logHandle);
    }
    if(serviceOpen)
    {
        ENT_LogClose();
    }
    remove_dir_contents(dirPath);
    return rc;
}

static int test_buffered_log_interval_zero_flushes_on_close(void)
{
    ENT_LOG logHandle = NULL;
    ENT_LOG_LEV_E level = LOG_LEV_INFO_E;
    bool buffered = true;
    int flushBatch = 10000;
    int flushIntervalMs = 0;
    char dirPath[256];
    char logFilePath[512];
    const char* token = "interval zero close-drain token ent002";
    int serviceOpen = 0;
    int tempDirCreated = 0;
    int rc = 1;

    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        fprintf(stderr, "failed to create temp interval-zero directory\n");
        return 1;
    }
    tempDirCreated = 1;
    format_log_file_path(logFilePath, sizeof(logFilePath), dirPath, "IntervalZeroModule");

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should initialize before interval-zero testing") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 1;

    if(expect_true(ENT_LogInitHandle(&logHandle, "IntervalZeroModule", ".") == ENT_SYS_NORMAL,
                   "ENT_LogInitHandle should create a handle for interval-zero testing") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_PATH_E, dirPath) == ENT_SYS_NORMAL,
                   "ENT_LogSetOption should set the interval-zero log path") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_LEVEL_E, &level) == ENT_SYS_NORMAL,
                   "ENT_LogSetOption should enable INFO writes for interval-zero testing") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_BUFFER_E, &buffered) == ENT_SYS_NORMAL,
                   "ENT_LogSetOption should enable buffered logging for interval-zero testing") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_FLUSH_BATCH_E, &flushBatch) == ENT_SYS_NORMAL,
                   "ENT_LogSetOption should apply a high flush batch for interval-zero testing") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_FLUSH_INTERVAL_E, &flushIntervalMs) == ENT_SYS_NORMAL,
                   "ENT_LogSetOption should accept flush interval zero") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogPrint(logHandle, "%s\n", token) == ENT_SYS_NORMAL,
                   "ENT_LogPrint should enqueue the interval-zero message") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogCloseHandle(logHandle) == ENT_SYS_NORMAL,
                   "ENT_LogCloseHandle should drain buffered interval-zero messages on close") != 0)
    {
        goto cleanup;
    }
    logHandle = NULL;

    if(expect_true(file_contains(logFilePath, token),
                   "interval-zero buffered message should be present after close") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                   "ENT_LogClose should shut down after interval-zero testing") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 0;
    rc = 0;

cleanup:
    if(logHandle != NULL)
    {
        ENT_LogCloseHandle(logHandle);
    }
    if(serviceOpen)
    {
        ENT_LogClose();
    }
    if(tempDirCreated)
    {
        remove_dir_contents(dirPath);
    }
    return rc;
}

static int test_buffered_log_flush_interval_writes_without_close(void)
{
    ENT_LOG logHandle = NULL;
    ENT_LOG_LEV_E level = LOG_LEV_INFO_E;
    bool buffered = true;
    int flushBatch = 10000;
    int flushIntervalMs = 20;
    char dirPath[256];
    char logFilePath[512];
    char readBuf[1024];
    int found = 0;
    int rc = 1;

    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        fprintf(stderr, "failed to create temp flush-interval directory\n");
        return 1;
    }

    format_log_file_path(logFilePath, sizeof(logFilePath), dirPath, "FlushIntervalModule");

    if(expect_true(ENT_LogInit() == 0, "ENT_LogInit should initialize before flush-interval testing") != 0)
    {
        goto cleanup;
    }

    if(expect_true(ENT_LogInitHandle(&logHandle, "FlushIntervalModule", dirPath) == 0,
                   "ENT_LogInitHandle should create a handle for flush-interval testing") != 0)
    {
        ENT_LogClose();
        goto cleanup;
    }

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_LEVEL_E, &level) == 0,
                   "ENT_LogSetOption should enable INFO writes for flush-interval testing") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        goto cleanup;
    }

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_BUFFER_E, &buffered) == 0,
                   "ENT_LogSetOption should enable buffered logging for flush-interval testing") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        goto cleanup;
    }

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_FLUSH_BATCH_E, &flushBatch) == 0,
                   "ENT_LogSetOption should apply custom flush batch for flush-interval testing") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        goto cleanup;
    }

    if(expect_true(ENT_LogSetOption(logHandle, ENT_LOG_FLUSH_INTERVAL_E, &flushIntervalMs) == 0,
                   "ENT_LogSetOption should apply custom flush interval") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        goto cleanup;
    }

    if(expect_true(ENT_LogPrint(logHandle, "flush interval line\n") == 0,
                   "ENT_LogPrint should enqueue flush-interval message") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        goto cleanup;
    }

    for(int i = 0; i < 100; ++i)
    {
        FILE* fp = ENT_FOpen(logFilePath, "r");
        memset(readBuf, 0, sizeof(readBuf));
        if(fp != NULL)
        {
            size_t nread = fread(readBuf, 1, sizeof(readBuf) - 1, fp);
            fclose(fp);
            if(nread > 0 && strstr(readBuf, "flush interval line") != NULL)
            {
                found = 1;
                break;
            }
        }
#ifdef _WIN32
        {
            ENT_LOG_CTX_INTERNAL* log = (ENT_LOG_CTX_INTERNAL*)logHandle;
            long long bytes;
            iENT_LogIoLock(log);
            bytes = iTestLogFileBytes(log->logFp);
            iENT_LogIoUnlock(log);
            if(bytes > 0)
            {
                found = 1;
                break;
            }
        }
#endif
        test_sleep_ms(10);
    }

    if(expect_true(found == 1,
                   "Buffered logging should flush by interval before close") != 0)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
        goto cleanup;
    }

    if(expect_true(ENT_LogCloseHandle(logHandle) == 0,
                   "ENT_LogCloseHandle should close handle after flush-interval testing") != 0)
    {
        ENT_LogClose();
        goto cleanup;
    }
    logHandle = NULL;

    if(expect_true(ENT_LogClose() == 0, "ENT_LogClose should shut down after flush-interval testing") != 0)
    {
        goto cleanup;
    }

    {
        FILE* fp = ENT_FOpen(logFilePath, "r");
        memset(readBuf, 0, sizeof(readBuf));
        if(expect_true(fp != NULL, "Flush-interval test should produce a log file") != 0)
        {
            goto cleanup;
        }
        if(fread(readBuf, 1, sizeof(readBuf) - 1, fp) <= 0)
        {
            fclose(fp);
            goto cleanup;
        }
        fclose(fp);
        if(expect_true(strstr(readBuf, "flush interval line") != NULL,
                       "Flush-interval message should persist to disk") != 0)
        {
            goto cleanup;
        }
    }

    rc = 0;

cleanup:
    if(logHandle != NULL)
    {
        ENT_LogCloseHandle(logHandle);
        ENT_LogClose();
    }
    remove_dir_contents(dirPath);
    return rc;
}

#if defined(__linux__)
typedef struct
{
    TEST_EVENT entered;
    TEST_EVENT release;
} TEST_BLOCKING_LOG_COOKIE;

typedef struct
{
    ENT_LOG logHandle;
    TEST_EVENT done;
    MSG_ID_T status;
} TEST_LOG_WRITE_THREAD_CTX;

static ssize_t test_blocking_cookie_write(void* cookie, const char* buffer, size_t size)
{
    TEST_BLOCKING_LOG_COOKIE* state = (TEST_BLOCKING_LOG_COOKIE*)cookie;
    (void)buffer;
    test_event_signal(&state->entered);
    test_event_wait(&state->release, -1);
    return (ssize_t)size;
}

static void* test_log_write_thread_proc(void* data)
{
    TEST_LOG_WRITE_THREAD_CTX* ctx = (TEST_LOG_WRITE_THREAD_CTX*)data;
    ctx->status = ENT_LogPrint(ctx->logHandle, "other handle remains writable\n");
    test_event_signal(&ctx->done);
    return NULL;
}

static int test_closing_buffered_handle_does_not_block_other_handles(void)
{
    ENT_LOG closingLog = NULL;
    ENT_LOG otherLog = NULL;
    ENT_LOG_LEV_E level = LOG_LEV_INFO_E;
    bool buffered = true;
    char dirPath[256];
    TEST_BLOCKING_LOG_COOKIE cookieState;
    TEST_CLOSE_THREAD_CTX closeCtx;
    TEST_LOG_WRITE_THREAD_CTX writeCtx;
    cookie_io_functions_t ioFunctions;
    FILE* cookieFile = NULL;
    pthread_t closeThread;
    pthread_t writeThread;
    int closeEventsReady = 0;
    int writeEventsReady = 0;
    int cookieEnteredReady = 0;
    int cookieReleaseReady = 0;
    int closeThreadStarted = 0;
    int writeThreadStarted = 0;
    int serviceOpen = 0;
    int bufferStopObserved = 0;
    int writerFinishedWhileCloseBlocked = 0;
    int failures = 0;
    int rc = 1;

    memset(&cookieState, 0, sizeof(cookieState));
    memset(&closeCtx, 0, sizeof(closeCtx));
    memset(&writeCtx, 0, sizeof(writeCtx));
    memset(&ioFunctions, 0, sizeof(ioFunctions));
    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        fprintf(stderr, "failed to create temp concurrent-close directory\n");
        return 1;
    }
    if(test_event_init(&cookieState.entered) != 0)
    {
        remove_dir_contents(dirPath);
        return expect_true(0, "blocking cookie events should initialize");
    }
    cookieEnteredReady = 1;
    if(test_event_init(&cookieState.release) != 0)
    {
        test_event_destroy(&cookieState.entered);
        remove_dir_contents(dirPath);
        return expect_true(0, "blocking cookie events should initialize");
    }
    cookieReleaseReady = 1;
    if(test_event_init(&closeCtx.done) != 0)
    {
        test_event_destroy(&cookieState.release);
        test_event_destroy(&cookieState.entered);
        remove_dir_contents(dirPath);
        return expect_true(0, "close completion event should initialize");
    }
    closeEventsReady = 1;
    if(test_event_init(&writeCtx.done) != 0)
    {
        test_event_destroy(&closeCtx.done);
        test_event_destroy(&cookieState.release);
        test_event_destroy(&cookieState.entered);
        remove_dir_contents(dirPath);
        return expect_true(0, "other-handle write completion event should initialize");
    }
    writeEventsReady = 1;

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL,
                   "ENT_LogInit should initialize before independent-handle close test") != 0)
    {
        goto cleanup;
    }
    serviceOpen = 1;
    if(expect_true(ENT_LogInitHandle(&closingLog, "BlockedCloseModule", dirPath) == ENT_SYS_NORMAL,
                   "closing handle should initialize") != 0 ||
       expect_true(ENT_LogInitHandle(&otherLog, "OtherHandleModule", dirPath) == ENT_SYS_NORMAL,
                   "other handle should initialize") != 0 ||
       expect_true(ENT_LogSetOption(closingLog, ENT_LOG_LEVEL_E, &level) == ENT_SYS_NORMAL,
                   "closing handle should accept INFO records") != 0 ||
       expect_true(ENT_LogSetOption(otherLog, ENT_LOG_LEVEL_E, &level) == ENT_SYS_NORMAL,
                   "other handle should accept INFO records") != 0)
    {
        goto cleanup;
    }

    ioFunctions.write = test_blocking_cookie_write;
    cookieFile = fopencookie(&cookieState, "w", ioFunctions);
    if(expect_true(cookieFile != NULL,
                   "blocking cookie stream should open for close-lock test") != 0 ||
       expect_true(setvbuf(cookieFile, NULL, _IONBF, 0) == 0,
                   "blocking cookie stream should be unbuffered") != 0)
    {
        goto cleanup;
    }
    iENT_LogIoLock((ENT_LOG_CTX_INTERNAL*)closingLog);
    ((ENT_LOG_CTX_INTERNAL*)closingLog)->logFp = cookieFile;
    ((ENT_LOG_CTX_INTERNAL*)closingLog)->nextCreate = time(NULL) + 86400;
    iENT_LogIoUnlock((ENT_LOG_CTX_INTERNAL*)closingLog);
    cookieFile = NULL;

    if(expect_true(ENT_LogSetOption(closingLog, ENT_LOG_BUFFER_E, &buffered) == ENT_SYS_NORMAL,
                   "closing handle should start a buffer worker") != 0 ||
       expect_true(ENT_LogPrint(closingLog, "block buffer worker\n") == ENT_SYS_NORMAL,
                   "closing handle should enqueue a message for the blocking worker") != 0)
    {
        goto cleanup;
    }
    if(expect_true(test_event_wait(&cookieState.entered, 2000) == 0,
                   "buffer worker should reach the blocking file writer") != 0)
    {
        goto cleanup;
    }

    closeCtx.logHandle = closingLog;
    closeCtx.closeRc = -999;
    if(expect_true(pthread_create(&closeThread, NULL, close_handle_thread_proc, &closeCtx) == 0,
                   "close thread should start while the buffer worker is blocked") != 0)
    {
        goto cleanup;
    }
    closeThreadStarted = 1;

    {
        int attempt;
        for(attempt = 0; attempt < 200; ++attempt)
        {
            int stopRequested = 0;
            pthread_mutex_lock(&((ENT_LOG_CTX_INTERNAL*)closingLog)->cs);
            stopRequested = ((ENT_LOG_CTX_INTERNAL*)closingLog)->bufferThreadStop ? 1 : 0;
            pthread_mutex_unlock(&((ENT_LOG_CTX_INTERNAL*)closingLog)->cs);
            if(stopRequested)
            {
                bufferStopObserved = 1;
                break;
            }
            test_sleep_ms(1);
        }
    }
    if(expect_true(bufferStopObserved,
                   "close should reach buffer-worker join while the file write is blocked") != 0 ||
       expect_true(test_event_wait(&closeCtx.done, 20) != 0,
                   "close should still be waiting for its own buffer worker") != 0)
    {
        goto cleanup;
    }

    writeCtx.logHandle = otherLog;
    writeCtx.status = -999;
    if(expect_true(pthread_create(&writeThread, NULL, test_log_write_thread_proc, &writeCtx) == 0,
                   "other-handle writer thread should start during close") != 0)
    {
        goto cleanup;
    }
    writeThreadStarted = 1;
    writerFinishedWhileCloseBlocked = test_event_wait(&writeCtx.done, 500) == 0;
    if(expect_true(writerFinishedWhileCloseBlocked,
                   "closing one handle should not hold the global lock while joining its worker") != 0)
    {
        goto cleanup;
    }
    if(expect_true(writeCtx.status == ENT_SYS_NORMAL,
                   "other-handle log write should succeed while close waits") != 0)
    {
        goto cleanup;
    }

    rc = 0;

cleanup:
    test_event_signal(&cookieState.release);
    if(closeThreadStarted)
    {
        pthread_join(closeThread, NULL);
        closeThreadStarted = 0;
        if(closeCtx.closeRc != ENT_SYS_NORMAL)
        {
            failures++;
        }
        closingLog = NULL;
    }
    if(writeThreadStarted)
    {
        pthread_join(writeThread, NULL);
        writeThreadStarted = 0;
        if(writeCtx.status != ENT_SYS_NORMAL)
        {
            failures++;
        }
    }
    if(cookieFile != NULL)
    {
        fclose(cookieFile);
        cookieFile = NULL;
    }
    if(closingLog != NULL)
    {
        ENT_LogCloseHandle(closingLog);
    }
    if(otherLog != NULL)
    {
        ENT_LogCloseHandle(otherLog);
    }
    if(serviceOpen)
    {
        ENT_LogClose();
    }
    if(writeEventsReady)
    {
        test_event_destroy(&writeCtx.done);
    }
    if(closeEventsReady)
    {
        test_event_destroy(&closeCtx.done);
    }
    if(cookieReleaseReady)
    {
        test_event_destroy(&cookieState.release);
    }
    if(cookieEnteredReady)
    {
        test_event_destroy(&cookieState.entered);
    }
    remove_dir_contents(dirPath);
    return (rc == 0 && failures == 0) ? 0 : 1;
}

static ssize_t test_fail_cookie_write(void* cookie, const char* buffer, size_t size)
{
    (void)cookie;
    (void)buffer;
    (void)size;
    errno = ENOSPC;
    return -1;
}

static int test_failed_force_flush_preserves_pending_count(void)
{
    ENT_LOG_CTX_INTERNAL log;
    char ioBuffer[64];
    cookie_io_functions_t ioFunctions;
    FILE* fp = NULL;
    MSG_ID_T flushStatus;
    int failures = 0;

    memset(&log, 0, sizeof(log));
    if(expect_true(pthread_mutex_init(&log.cs, NULL) == 0,
                   "logger mutex should initialize for failed-flush regression test") != 0)
    {
        return 1;
    }
    log.isBuffer = true;
    log.pendingFlushes = 3;
    log.flushBatch = 100;
    log.flushIntervalMs = 25;

    memset(&ioFunctions, 0, sizeof(ioFunctions));
    ioFunctions.write = test_fail_cookie_write;
    fp = fopencookie(NULL, "w", ioFunctions);
    if(expect_true(fp != NULL, "failing cookie stream should open for failed-flush regression test") != 0)
    {
        pthread_mutex_destroy(&log.cs);
        return 1;
    }
    if(expect_true(setvbuf(fp, ioBuffer, _IOFBF, sizeof(ioBuffer)) == 0,
                   "test stream should use a buffer") != 0 ||
       expect_true(fwrite("x", 1, 1, fp) == 1,
                   "test byte should remain buffered before flush") != 0)
    {
        fclose(fp);
        pthread_mutex_destroy(&log.cs);
        return 1;
    }

    flushStatus = iENT_LogFlushMaybe(&log, fp, true);
    failures += expect_true(flushStatus == ENT_LOG_IO_FAILED,
                            "forced flush to a failing stream should report an I/O failure");
    failures += expect_true(log.pendingFlushes == 3,
                            "failed forced flush should preserve pending flush state");
    failures += expect_true(log.lastFlushMs > 0,
                            "failed buffered flush should record an attempt time for retry backoff");

    fclose(fp);
    pthread_mutex_destroy(&log.cs);
    return failures;
}
#endif

#ifndef _WIN32
static pthread_mutex_t sInitGateLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sInitGateCv = PTHREAD_COND_INITIALIZER;
static int sInitGateEnabled;
static int sInitGateEntered;
static int sInitGateRelease;
#endif

#ifdef _WIN32
static __declspec(thread) bool sFailNextBufferStop;
#else
static __thread bool sFailNextBufferStop;
#endif
bool iENT_LogTestFailBufferStop(void)
{
    bool fail = sFailNextBufferStop;
    sFailNextBufferStop = false;
    return fail;
}

/* Keeps the rollover failing while the flag is set, so the caller can check
 * the fallback write path for every record it sends. */
static bool sFailRollCheck;
bool iENT_LogTestFailRollCheck(void)
{
    return sFailRollCheck;
}

/* The directory-handoff fixture owns its only live handle. Arm before
 * starting its worker and inspect only after close has joined that worker. */
static bool sFailRollClose;
bool iENT_LogTestFailRollClose(void)
{
    if(!sFailRollClose)
        return false;
    sFailRollClose = false;
    return true;
}

void iENT_LogTestCtxInitReserved(void)
{
#ifndef _WIN32
    pthread_mutex_lock(&sInitGateLock);
    if(sInitGateEnabled)
    {
        sInitGateEntered = 1;
        pthread_cond_broadcast(&sInitGateCv);
        while(!sInitGateRelease)
        {
            pthread_cond_wait(&sInitGateCv, &sInitGateLock);
        }
    }
    pthread_mutex_unlock(&sInitGateLock);
#endif
}

#ifndef _WIN32
typedef struct CTX_INIT_PROBE
{
    ENT_LOG_CTX ctx;
    ENT_LOG handle;
    MSG_ID_T status;
    const char* path;
} CTX_INIT_PROBE;

static void* ctx_init_thread(void* data)
{
    CTX_INIT_PROBE* probe = (CTX_INIT_PROBE*)data;
    probe->status = ENT_LogCtxInitHandle(probe->ctx, &probe->handle, "InitWinner", probe->path);
    return NULL;
}

static int test_ctx_init_reserves_ownership(void)
{
    CTX_INIT_PROBE probe = {0};
    ENT_LOG loser = NULL;
    pthread_t worker;
    char dirPath[512];
    int failed = 0;
    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0) return 1;
    probe.path = dirPath;
    if(ENT_LogInit() != ENT_SYS_NORMAL || ENT_LogCtxInit(&probe.ctx) != ENT_SYS_NORMAL) return 1;
    pthread_mutex_lock(&sInitGateLock);
    sInitGateEnabled = 1;
    sInitGateEntered = sInitGateRelease = 0;
    pthread_mutex_unlock(&sInitGateLock);
    if(pthread_create(&worker, NULL, ctx_init_thread, &probe) != 0) return 1;
    pthread_mutex_lock(&sInitGateLock);
    while(!sInitGateEntered) pthread_cond_wait(&sInitGateCv, &sInitGateLock);
    pthread_mutex_unlock(&sInitGateLock);
    failed += expect_true(ENT_LogCtxInitHandle(probe.ctx, &loser, "InitLoser", dirPath) == ENT_LOG_BAD_HANDLE && loser == NULL,
                          "concurrent ctx initialization must reject the second owner");
    pthread_mutex_lock(&sInitGateLock);
    sInitGateRelease = 1;
    pthread_cond_broadcast(&sInitGateCv);
    pthread_mutex_unlock(&sInitGateLock);
    pthread_join(worker, NULL);
    sInitGateEnabled = 0;
    failed += expect_true(probe.status == ENT_SYS_NORMAL && probe.handle != NULL,
                          "reserved initializer must publish its owned handle");
    failed += expect_true(ENT_LogCtxClose(probe.ctx) == ENT_SYS_NORMAL && ENT_LogClose() == ENT_SYS_NORMAL,
                          "ctx close must reclaim the single handle without leaking service ownership");
    remove_dir_contents(dirPath);
    return failed;
}
#endif

static int test_ctx_completed_io_error_releases_context(void)
{
    ENT_LOG_CTX ctx = NULL;
    ENT_LOG handle = NULL;
    char dirPath[512];
    int failed = 0;
    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0) return 1;
    if(ENT_LogInit() != ENT_SYS_NORMAL || ENT_LogCtxInit(&ctx) != ENT_SYS_NORMAL) return 1;
    {
        char badPath[600];
        FILE* fp;
        snprintf(badPath, sizeof(badPath), "%s/not-a-directory", dirPath);
        fp = ENT_FOpen(badPath, "w");
        if(fp == NULL) return 1;
        fclose(fp);
        failed += expect_true(ENT_LogCtxInitHandle(ctx, &handle, "FailedInit", badPath) == ENT_LOG_PATH_FAILED && handle == NULL,
                              "failed ctx initialization must clear its output and release the reservation");
    }
    if(ENT_LogCtxInitHandle(ctx, &handle, "CtxIoFailure", dirPath) != ENT_SYS_NORMAL) return 1;
    ((ENT_LOG_CTX_INTERNAL*)handle)->bufferIoStatus = ENT_LOG_IO_FAILED;
    failed += expect_true(iExample_LogCtxClose(&ctx) == ENT_LOG_IO_FAILED && ctx == NULL,
                          "ctx close must report completed logger I/O failure");
    handle = NULL;
    failed += expect_true(iExample_LogCtxClose(&ctx) == ENT_SYS_NORMAL && ctx == NULL,
                          "the owner helper must not pass a released context back to the library");
    failed += expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                          "completed I/O failure must not leave an orphaned active context");
    remove_dir_contents(dirPath);
    return failed;
}

typedef enum
{
    TEST_CLOSE_CONTEXT,
    TEST_CLOSE_CONTEXT_HANDLE,
    TEST_CLOSE_EXPLICIT,
    TEST_CLOSE_DEFAULT
} TEST_PATH_CLOSE;

/* Used only to dispose of fixture slots after a completed close. Never
 * call the raw API again with a slot from a terminal return. */
static bool test_close_completed(MSG_ID_T status)
{
    return status == ENT_SYS_NORMAL || status == ENT_LOG_IO_FAILED ||
           status == ENT_LOG_PATH_FAILED;
}

static int test_log_service_registration_cycle(const char* dir)
{
    ENT_LOG_CTX ctx = NULL;
    ENT_LOG handle = NULL;
    bool defaultOpen = false;
    MSG_ID_T status;
    int failed = 0;

    if(expect_true(ENT_LogCtxInit(&ctx) == ENT_LOG_NOT_INITIALIZED && ctx == NULL,
                   "closed service must reject context registration") ||
       expect_true(ENT_LogCtxInit(NULL) == ENT_LOG_NOT_INITIALIZED,
                   "closed service retains context-init error precedence") ||
       expect_true(ENT_LogInitHandle(NULL, "RegistryDefault", dir) == ENT_LOG_NOT_INITIALIZED,
                   "closed service must reject default registration") ||
       expect_true(ENT_LogInitHandle(&handle, "RegistryExplicit", dir) == ENT_LOG_NOT_INITIALIZED && handle == NULL,
                   "closed service must reject explicit registration"))
    {
        return -1;
    }
    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL, "service must initialize"))
    {
        return -1;
    }
    failed += expect_true(ENT_LogInit() == ENT_LOG_NON_FATAL,
                          "duplicate service init must not add ownership");
    failed += expect_true(ENT_LogCtxInit(NULL) == ENT_LOG_BAD_ARGUMENT,
                          "open service must reject a missing context output");
    if(failed)
    {
        goto cleanup;
    }

    status = ENT_LogCtxInit(&ctx);
    if(expect_true(status == ENT_SYS_NORMAL && ctx != NULL, "register empty context"))
    {
        if(ctx != NULL) return -1;
        failed++;
        goto cleanup;
    }
    status = ENT_LogInitHandle(NULL, "RegistryDefault", dir);
    if(expect_true(status == ENT_SYS_NORMAL, "register default handle"))
    {
        if(status == ENT_LOG_NON_FATAL) return -1;
        failed++;
        goto cleanup;
    }
    defaultOpen = true;
    status = ENT_LogInitHandle(&handle, "RegistryExplicit", dir);
    if(expect_true(status == ENT_SYS_NORMAL && handle != NULL, "register explicit handle"))
    {
        if(handle != NULL) return -1;
        failed++;
        goto cleanup;
    }
    if(expect_true(ENT_LogClose() == ENT_LOG_IN_USE, "registered objects must keep the service open"))
    {
        return -1;
    }

cleanup:
    /* All objects are fixture owned; stop if their close disposition is unknown. */
    if(defaultOpen)
    {
        status = ENT_LogCloseHandle(NULL);
        if(!test_close_completed(status)) return -1;
        failed += expect_true(status == ENT_SYS_NORMAL, "release default handle normally");
        if((handle != NULL || ctx != NULL) &&
           expect_true(ENT_LogClose() == ENT_LOG_IN_USE, "remaining objects must keep the service open"))
        {
            return -1;
        }
    }
    if(handle != NULL)
    {
        status = ENT_LogCloseHandle(handle);
        if(!test_close_completed(status)) return -1;
        handle = NULL;
        failed += expect_true(status == ENT_SYS_NORMAL, "release explicit handle normally");
        if(ctx != NULL && expect_true(ENT_LogClose() == ENT_LOG_IN_USE, "empty context must keep the service open"))
        {
            return -1;
        }
    }
    if(ctx != NULL)
    {
        status = ENT_LogCtxClose(ctx);
        if(!test_close_completed(status)) return -1;
        ctx = NULL;
        failed += expect_true(status == ENT_SYS_NORMAL, "release empty context normally");
    }
    if(expect_true(ENT_LogClose() == ENT_SYS_NORMAL, "last release must permit service close") ||
       expect_true(ENT_LogClose() == ENT_LOG_NOT_INITIALIZED, "repeated service close must report closed state"))
    {
        return -1;
    }
    return failed;
}

static int test_log_service_registration_order(void)
{
    char dir[256];
    int i, failed = 0;

    if(make_temp_dir(dir, sizeof(dir)) != 0) return 1;
    /* The second ordinary cycle verifies that the service and registry can be reused. */
    for(i = 0; i < 2; ++i)
    {
        int result = test_log_service_registration_cycle(dir);
        if(result < 0) return -1;
        failed += result;
        if(result == 0)
        {
            printf("PASS service registry cycle %d\n", i + 1);
        }
    }
    remove_dir_contents(dir);
    return failed;
}

static int test_buffered_path_close(TEST_PATH_CLOSE target, const char* name)
{
    ENT_LOG_CTX ctx = NULL;
    ENT_LOG handle = NULL;
    bool buffering = true;
    bool serviceOpen = false;
    bool handleOpen = false;
    bool contextOwned = target == TEST_CLOSE_CONTEXT || target == TEST_CLOSE_CONTEXT_HANDLE;
    bool defaultHandle = target == TEST_CLOSE_DEFAULT;
    int failed = 0;
    MSG_ID_T status;
    char dir[256];
    char path[512];

    printf("Close case: %s\n", name);
    fflush(stdout);
    if(make_temp_dir(dir, sizeof(dir)) != 0)
    {
        return 1;
    }
    format_log_file_path(path, sizeof(path), dir, "ClosePath");
    if(ENT_LogInit() != ENT_SYS_NORMAL)
    {
        failed = 1;
        goto cleanup;
    }
    serviceOpen = true;
    if(contextOwned)
    {
        if(ENT_LogCtxInit(&ctx) != ENT_SYS_NORMAL)
        {
            failed = 1;
            goto cleanup;
        }
        status = ENT_LogCtxInitHandle(ctx, &handle, "ClosePath", dir);
    }
    else
    {
        status = ENT_LogInitHandle(defaultHandle ? NULL : &handle, "ClosePath", dir);
    }
    if(status != ENT_SYS_NORMAL)
    {
        failed = 1;
        goto cleanup;
    }
    handleOpen = true;

    /* Open a real ordinary stream, then request the existing path again.
     * The next buffered write attempts a normal rollover of that stream. */
    status = contextOwned ? ENT_LogCtxWarn(ctx, handle, "ordinary before path error\n") :
                            ENT_LogWarn(handle, "ordinary before path error\n");
    if(status != ENT_SYS_NORMAL)
    {
        failed = 1;
        goto cleanup;
    }
    status = contextOwned ? ENT_LogCtxSetOption(ctx, handle, ENT_LOG_PATH_E, dir) :
                            ENT_LogSetOption(handle, ENT_LOG_PATH_E, dir);
    if(status != ENT_SYS_NORMAL)
    {
        failed = 1;
        goto cleanup;
    }

    /* Existing ordinary I/O substitute. Set before starting the worker;
     * restore only after its successful join at terminal close. */
    sFailRollCheck = true;
    status = contextOwned ? ENT_LogCtxSetOption(ctx, handle, ENT_LOG_BUFFER_E, &buffering) :
                            ENT_LogSetOption(handle, ENT_LOG_BUFFER_E, &buffering);
    if(status != ENT_SYS_NORMAL)
    {
        failed = 1;
        goto cleanup;
    }
    status = contextOwned ? ENT_LogCtxWarn(ctx, handle, "ordinary buffered path record\n") :
                            ENT_LogWarn(handle, "ordinary buffered path record\n");
    if(expect_true(status == ENT_SYS_NORMAL, "buffered path record must be accepted"))
    {
        failed = 1;
        goto cleanup;
    }

    if(target == TEST_CLOSE_CONTEXT)
    {
        status = iExample_LogCtxClose(&ctx);
    }
    else if(target == TEST_CLOSE_CONTEXT_HANDLE)
    {
        status = ENT_LogCtxCloseHandle(ctx, handle);
    }
    else
    {
        status = ENT_LogCloseHandle(handle);
    }
    if(!test_close_completed(status))
    {
        fprintf(stderr, "unexpected nonterminal close status %d in %s\n", (int)status, name);
        /* Do not reset the worker hook or retry an unknown close disposition. */
        return -1;
    }
    handle = NULL;
    handleOpen = false;
    sFailRollCheck = false;
    failed += expect_true(status == ENT_LOG_PATH_FAILED,
                          "completed close must retain the buffered path error");
    if(target == TEST_CLOSE_CONTEXT)
    {
        ENT_LOG_CTX empty = NULL;
        bool cleared = memcmp(&ctx, &empty, sizeof(ctx)) == 0;
        /* The status already proves release, even with an old example
         * helper that failed to clear its owner slot. Discard that slot
         * without evaluating the old pointer or passing it back to the
         * library. Compare the slot representation of NULL on our ABIs. */
        ctx = NULL;
        failed += expect_true(cleared, "terminal PATH_FAILED must clear the context owner slot");
        if(cleared)
        {
            failed += expect_true(iExample_LogCtxClose(&ctx) == ENT_SYS_NORMAL && ctx == NULL,
                                  "a cleared owner slot may be closed again");
        }
    }
    failed += expect_true(file_contains(path, "ordinary before path error") &&
                          file_contains(path, "ordinary buffered path record"),
                          "accepted ordinary records must reach the previous stream");

    if(target == TEST_CLOSE_CONTEXT_HANDLE)
    {
        status = ENT_LogCtxInitHandle(ctx, &handle, "Replacement", dir);
        if(expect_true(status == ENT_SYS_NORMAL && handle != NULL,
                       "terminal handle close must leave the context free to create another handle"))
        {
            failed = 1;
            goto cleanup;
        }
        handleOpen = true;
    }
    else if(defaultHandle)
    {
        status = ENT_LogInitHandle(NULL, "Replacement", dir);
        if(expect_true(status == ENT_SYS_NORMAL,
                       "terminal default close must permit default reinitialization"))
        {
            failed = 1;
            goto cleanup;
        }
        handleOpen = true;
    }

cleanup:
    /* Only live, fixture-owned objects reach this cleanup. */
    if(ctx != NULL)
    {
        status = ENT_LogCtxClose(ctx);
        if(!test_close_completed(status))
        {
            return -1;
        }
        ctx = NULL;
        handle = NULL;
        handleOpen = false;
        failed += expect_true(status == ENT_SYS_NORMAL, "close remaining context normally");
    }
    else if(handleOpen)
    {
        status = ENT_LogCloseHandle(handle);
        if(!test_close_completed(status))
        {
            return -1;
        }
        handle = NULL;
        handleOpen = false;
        failed += expect_true(status == ENT_SYS_NORMAL, "close remaining handle normally");
    }
    sFailRollCheck = false;
    if(serviceOpen && expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                                  "terminal close must release service ownership"))
    {
        return -1;
    }
    remove_dir_contents(dir);
    if(!failed)
    {
        printf("PASS %s: PATH_FAILED, correct owner disposition, service closed\n", name);
    }
    return failed;
}

static int test_log_path_close_contract(void)
{
    int failed = 0;
    const char* names[] = {"context-owner", "context-handle", "explicit-handle", "default-handle"};
    int i;

    for(i = 0; i < 4; ++i)
    {
        int result = test_buffered_path_close((TEST_PATH_CLOSE)i, names[i]);
        if(result < 0)
        {
            return -1;
        }
        failed += result;
    }
    return failed;
}

static int test_ctx_retryable_close_preserves_owner_slot(void)
{
    ENT_LOG_CTX ctx = NULL;
    ENT_LOG_CTX original;
    ENT_LOG handle = NULL;
    bool buffering = true;
    char dirPath[512];
    int failed = 0;
    if(make_temp_dir(dirPath, sizeof(dirPath)) != 0)
    {
        return 1;
    }
    if(ENT_LogInit() != ENT_SYS_NORMAL || ENT_LogCtxInit(&ctx) != ENT_SYS_NORMAL ||
       ENT_LogCtxInitHandle(ctx, &handle, "RetryClose", dirPath) != ENT_SYS_NORMAL ||
       ENT_LogCtxSetOption(ctx, handle, ENT_LOG_BUFFER_E, &buffering) != ENT_SYS_NORMAL)
    {
        return 1;
    }
    original = ctx;
    sFailNextBufferStop = true;
    failed += expect_true(iExample_LogCtxClose(&ctx) == ENT_LOG_THREAD_FAILED && ctx == original,
                          "incomplete worker teardown must preserve the owner slot for retry");
    failed += expect_true(ENT_LogClose() == ENT_LOG_IN_USE,
                          "a retryable context and worker must keep the service alive");
    failed += expect_true(iExample_LogCtxClose(&ctx) == ENT_SYS_NORMAL && ctx == NULL,
                          "retry must join the worker, release the context and clear the slot");
    failed += expect_true(iExample_LogCtxClose(&ctx) == ENT_SYS_NORMAL,
                          "a completed retry must be idempotent through the owner helper");
    failed += expect_true(ENT_LogClose() == ENT_SYS_NORMAL,
                          "retry must leave no registered context or worker behind");
    remove_dir_contents(dirPath);
    return failed;
}


#if defined(__linux__)
extern time_t ENT_LogTestNextMidnight(time_t nowTime);

static int test_calendar_midnight_handles_dst(void)
{
    char* previous = getenv("TZ");
    char* saved = previous == NULL ? NULL : strdup(previous);
    struct tm day;
    struct tm nextTm;
    time_t midday, midnight, next;
    int failed = 0;
    if(previous != NULL && saved == NULL) return 1;
    if(setenv("TZ", "EST5EDT,M3.2.0/2,M11.1.0/2", 1) != 0)
    {
        free(saved);
        return 1;
    }
    tzset();
    memset(&day, 0, sizeof(day));
    day.tm_year = 2025 - 1900;
    day.tm_mon = 2;
    day.tm_mday = 9;
    day.tm_hour = 12;
    day.tm_isdst = -1;
    midday = mktime(&day);
    day.tm_hour = 0;
    day.tm_isdst = -1;
    midnight = mktime(&day);
    next = ENT_LogTestNextMidnight(midday);
    localtime_r(&next, &nextTm);
    failed += expect_true(nextTm.tm_mon == 2 && nextTm.tm_mday == 10 &&
                          nextTm.tm_hour == 0 && next - midnight == 23 * 3600,
                          "Spring DST rollover must use next local midnight (23h day)");
    memset(&day, 0, sizeof(day));
    day.tm_year = 2025 - 1900;
    day.tm_mon = 10;
    day.tm_mday = 2;
    day.tm_hour = 12;
    day.tm_isdst = -1;
    midday = mktime(&day);
    day.tm_hour = 0;
    day.tm_isdst = -1;
    midnight = mktime(&day);
    next = ENT_LogTestNextMidnight(midday);
    localtime_r(&next, &nextTm);
    failed += expect_true(nextTm.tm_mon == 10 && nextTm.tm_mday == 3 &&
                          nextTm.tm_hour == 0 && next - midnight == 25 * 3600,
                          "Fall DST rollover must use next local midnight (25h day)");
    if(saved != NULL)
    {
        setenv("TZ", saved, 1);
        free(saved);
    }
    else unsetenv("TZ");
    tzset();
    return failed;
}
#endif

static int test_log_file_name_rejects_truncation(void)
{
    char buffer[64];
    char expected[64];
    size_t required;
    int failed = 0;

    snprintf(expected, sizeof(expected), "audit%slog_20261017.log", ENT_FILE_SEP);
    required = strlen(expected) + 1;

    failed += expect_true(ENT_LogTestBuildFileName(buffer, sizeof(buffer),
                         "audit", "log", "20261017") == ENT_SYS_NORMAL &&
                         strcmp(buffer, expected) == 0,
                         "Log filename builder should preserve the complete path");
    failed += expect_true(ENT_LogTestBuildFileName(buffer, required,
                         "audit", "log", "20261017") == ENT_SYS_NORMAL &&
                         strcmp(buffer, expected) == 0,
                         "Exactly fitting log filename should be accepted");

    memset(buffer, 'X', sizeof(buffer));
    failed += expect_true(ENT_LogTestBuildFileName(buffer, required - 1,
                         "audit", "log", "20261017") == ENT_LOG_PATH_FAILED &&
                         buffer[0] == '\0',
                         "Truncated log filename must fail without returning a usable partial path");
    failed += expect_true(ENT_LogTestBuildFileName(buffer, sizeof(buffer),
                         NULL, "log", "20261017") == ENT_SYS_NORMAL &&
                         strcmp(buffer, "log_20261017.log") == 0,
                         "The current-directory log filename must not acquire a separator");
    failed += expect_true(ENT_LogTestBuildFileName(buffer, 0,
                         NULL, "log", "20261017") == ENT_LOG_BAD_ARGUMENT,
                         "Zero-capacity filename buffers must be rejected");
    return failed;
}

/* A failed daily rollover must be reported without dropping the record:
 * the message still reaches the current stream, exactly like the buffered
 * path does. */
static int test_rollover_failure_keeps_record_in_current_stream(void)
{
    char first[256], second[256], firstFile[512], secondFile[512];
    ENT_LOG handle = NULL;
    int service = 0, failed = 0;
    MSG_ID_T printSts = ENT_SYS_NORMAL;
    MSG_ID_T rawSts = ENT_SYS_NORMAL;

    if(make_temp_dir(first, sizeof(first)) != 0) return 1;
    if(make_temp_dir(second, sizeof(second)) != 0)
    {
        remove_dir_contents(first);
        return 1;
    }
    format_log_file_path(firstFile, sizeof(firstFile), first, "RollFail");
    format_log_file_path(secondFile, sizeof(secondFile), second, "RollFail");
    if(ENT_LogInit() != ENT_SYS_NORMAL) { failed = 1; goto DONE; }
    service = 1;
    if(ENT_LogInitHandle(&handle, "RollFail", first) != ENT_SYS_NORMAL ||
       ENT_LogWarn(handle, "before rollover failure\n") != ENT_SYS_NORMAL)
    {
        failed = 1;
        goto DONE;
    }

    /* Force a rollover attempt, then make every rollover fail. */
    sFailRollCheck = true;
    if(ENT_LogSetOption(handle, ENT_LOG_PATH_E, second) != ENT_SYS_NORMAL)
    {
        sFailRollCheck = false;
        failed = 1;
        goto DONE;
    }
    printSts = ENT_LogWarn(handle, "print during rollover failure\n");
    rawSts = ENT_LogRaw(handle, "raw during rollover failure\n");
    sFailRollCheck = false;

DONE:
    sFailRollCheck = false;
    if(handle != NULL && ENT_LogCloseHandle(handle) != ENT_SYS_NORMAL) failed = 1;
    if(service && ENT_LogClose() != ENT_SYS_NORMAL) failed = 1;
    if(!failed)
    {
        failed += expect_true(printSts == ENT_LOG_PATH_FAILED,
                              "A failed rollover must be reported to the caller");
        failed += expect_true(rawSts == ENT_LOG_PATH_FAILED,
                              "A failed rollover must be reported for raw writes too");
        failed += expect_true(file_contains(firstFile, "before rollover failure") &&
                              file_contains(firstFile, "print during rollover failure") &&
                              file_contains(firstFile, "raw during rollover failure"),
                              "Records must survive a failed rollover in the current stream");
        failed += expect_true(!file_contains(secondFile, "during rollover failure"),
                              "A failed rollover must not create the target file");
    }
    remove_dir_contents(first);
    remove_dir_contents(second);
    return failed;
}

static int test_log_path_change_after_open_switches_files(void)
{
    char first[256], second[256], firstFile[512], secondFile[512];
    ENT_LOG handle = NULL;
    int service = 0, failed = 0;
    if(make_temp_dir(first, sizeof(first)) != 0) return 1;
    if(make_temp_dir(second, sizeof(second)) != 0)
    {
        remove_dir_contents(first);
        return 1;
    }
    format_log_file_path(firstFile, sizeof(firstFile), first, "PathSwitch");
    format_log_file_path(secondFile, sizeof(secondFile), second, "PathSwitch");
    if(ENT_LogInit() != ENT_SYS_NORMAL) { failed = 1; goto DONE; }
    service = 1;
    if(ENT_LogInitHandle(&handle, "PathSwitch", first) != ENT_SYS_NORMAL ||
       ENT_LogWarn(handle, "before switch\n") != ENT_SYS_NORMAL ||
       ENT_LogSetOption(handle, ENT_LOG_PATH_E, second) != ENT_SYS_NORMAL ||
       ENT_LogWarn(handle, "after switch\n") != ENT_SYS_NORMAL)
        failed = 1;
DONE:
    if(handle != NULL && ENT_LogCloseHandle(handle) != ENT_SYS_NORMAL) failed = 1;
    if(service && ENT_LogClose() != ENT_SYS_NORMAL) failed = 1;
    if(!failed)
    {
        failed += expect_true(file_contains(firstFile, "before switch") &&
                              !file_contains(firstFile, "after switch"),
                              "Before-switch log must remain in the original directory");
        failed += expect_true(file_contains(secondFile, "after switch") &&
                              !file_contains(secondFile, "before switch"),
                              "Updated log directory must receive new records immediately");
    }
    remove_dir_contents(first);
    remove_dir_contents(second);
    return failed;
}

static int test_remove_empty_dir(const char* path)
{
#ifdef _WIN32
    return RemoveDirectoryA(path) ? 0 : -1;
#else
    return rmdir(path);
#endif
}

static int test_restore_dir(const char* path)
{
#ifdef _WIN32
    return CreateDirectoryA(path, NULL) ? 0 : -1;
#else
    return mkdir(path, 0700);
#endif
}

static int test_handoff_record(ENT_LOG handle, bool buffered, bool raw,
                              const char* message, MSG_ID_T syncStatus)
{
    MSG_ID_T status = raw ? ENT_LogRaw(handle, "%s", message) :
                            ENT_LogWarn(handle, "%s", message);
    if(expect_true(status == (buffered ? ENT_SYS_NORMAL : syncStatus), message))
        return 1;
    if(buffered)
    {
        long long deadline = iENT_LogNowMs() + 5000;
        ENT_LOG_BUFFER_STATS_T stats;
        do
        {
            if(ENT_LogGetBufferStats(handle, &stats) != ENT_SYS_NORMAL)
                return 1;
            if(stats.queuedBytes == 0)
                return 0;
            test_sleep_ms(5);
        } while(iENT_LogNowMs() < deadline);
        return expect_true(0, "handoff record must be processed before the next path update");
    }
    return 0;
}

typedef struct
{
    long long bytes;
    time_t nextCreate;
} TEST_HANDOFF_IO_STATE;

static TEST_HANDOFF_IO_STATE test_handoff_io_state(ENT_LOG handle)
{
    ENT_LOG_CTX_INTERNAL* log = (ENT_LOG_CTX_INTERNAL*)handle;
    TEST_HANDOFF_IO_STATE state;
    iENT_LogIoLock(log);
    state.bytes = iTestLogFileBytes(log->logFp);
    state.nextCreate = log->nextCreate;
    iENT_LogIoUnlock(log);
    return state;
}

static int test_handoff_flushed(const char* dir, const char* record,
                                TEST_HANDOFF_IO_STATE before, TEST_HANDOFF_IO_STATE after)
{
    if(before.bytes < 0 || after.bytes < 0)
        return expect_true(0, "observe handoff file sizes without flushing the stream");
    if(before.nextCreate == after.nextCreate)
        return expect_true(after.bytes >= before.bytes + (long long)strlen(record),
                           "same-file handoff must flush the previous record before switching directories");
    else
    {
        /* If local midnight occurred, the previous record is in the now
         * closed dated file, not in the current stream's size. */
        time_t previousDay = before.nextCreate - 1;
        struct tm day;
        char dayStr[9];
        char path[512];
#ifdef _WIN32
        if(localtime_s(&day, &previousDay) != 0) return 1;
#else
        if(localtime_r(&previousDay, &day) == NULL) return 1;
#endif
        if(strftime(dayStr, sizeof(dayStr), "%Y%m%d", &day) == 0 ||
           ENT_LogTestBuildFileName(path, sizeof(path), dir, "Handoff", dayStr) != ENT_SYS_NORMAL)
            return 1;
        return expect_true(file_contains(path, record), "dated handoff must flush the previous record");
    }
}

/* Verify every record's exact suffix, including its newline, and count
 * duplicates. The fixture directories contain only these synthetic logs. */
static int test_handoff_read(const char* path, const char* const* records,
                             size_t count, int* matches, bool allowDiagnostics)
{
    FILE* fp = ENT_FOpen(path, "r");
    char line[512];
    int failed = 0;
    if(fp == NULL)
        return expect_true(0, "could not read back the handoff records");
    while(fgets(line, sizeof(line), fp) != NULL)
    {
        size_t i;
        for(i = 0; i < count; ++i)
        {
            const char* record = strstr(line, records[i]);
            if(record != NULL && strcmp(record, records[i]) == 0)
            {
                matches[i]++;
                break;
            }
        }
        if(i == count && !allowDiagnostics)
            failed += expect_true(0, "unexpected record in the handoff file");
    }
    failed += expect_true(!ferror(fp), "handoff file must be read completely");
    failed += expect_true(fclose(fp) == 0, "handoff readback must close normally");
    return failed;
}

/* Read all dates in the temporary directory, so a normal local midnight
 * during the test does not invalidate its expected filenames. */
static int test_handoff_records(const char* dir, const char* const* records, size_t count)
{
    int matches[5] = {0};
    char child[512];
    int failed = 0;
    size_t i;
    if(count > sizeof(matches) / sizeof(matches[0]))
        return 1;
#ifdef _WIN32
    {
        WIN32_FIND_DATAA data;
        HANDLE files;
        snprintf(child, sizeof(child), "%s\\*.log", dir);
        files = FindFirstFileA(child, &data);
        if(files == INVALID_HANDLE_VALUE)
            return expect_true(0, "expected at least one handoff log file");
        do
        {
            snprintf(child, sizeof(child), "%s\\%s", dir, data.cFileName);
            failed += test_handoff_read(child, records, count, matches, false);
        } while(FindNextFileA(files, &data));
        failed += expect_true(GetLastError() == ERROR_NO_MORE_FILES, "enumerate all handoff log files");
        failed += expect_true(FindClose(files) != 0, "close handoff file enumeration");
    }
#else
    {
        DIR* files = opendir(dir);
        struct dirent* data;
        if(files == NULL)
            return 1;
        for(;;)
        {
            errno = 0;
            data = readdir(files);
            if(data == NULL)
            {
                failed += expect_true(errno == 0, "enumerate all handoff log files");
                break;
            }
            if(strcmp(data->d_name, ".") == 0 || strcmp(data->d_name, "..") == 0)
                continue;
            snprintf(child, sizeof(child), "%s/%s", dir, data->d_name);
            failed += test_handoff_read(child, records, count, matches, false);
        }
        failed += expect_true(closedir(files) == 0, "close handoff file enumeration");
    }
#endif
    for(i = 0; i < count; ++i)
        failed += expect_true(matches[i] == 1, records[i]);
    return failed;
}

static int test_capture_stderr(const char* path, FILE** capture, int* savedFd)
{
    FILE* fp = ENT_FOpen(path, "w");
    int fd;
    if(fp == NULL)
        return 1;
    if(fflush(stderr) == 0)
    {
#ifdef _WIN32
        fd = _dup(_fileno(stderr));
        if(fd >= 0)
        {
            if(_dup2(_fileno(fp), _fileno(stderr)) == 0)
            {
                *capture = fp;
                *savedFd = fd;
                return 0;
            }
            _close(fd);
        }
#else
        fd = dup(fileno(stderr));
        if(fd >= 0)
        {
            if(dup2(fileno(fp), fileno(stderr)) >= 0)
            {
                *capture = fp;
                *savedFd = fd;
                return 0;
            }
            close(fd);
        }
#endif
    }
    fclose(fp);
    return 1;
}

static int test_finish_capture(FILE* capture, int savedFd)
{
    int failed = expect_true(fflush(stderr) == 0, "flush captured stderr");
    bool restored;
#ifdef _WIN32
    restored = _dup2(savedFd, _fileno(stderr)) == 0;
    failed += expect_true(_close(savedFd) == 0, "close saved stderr descriptor");
#else
    restored = dup2(savedFd, fileno(stderr)) >= 0;
    failed += expect_true(close(savedFd) == 0, "close saved stderr descriptor");
#endif
    failed += expect_true(fclose(capture) == 0, "close captured stderr");
    if(!restored)
    {
        printf("Could not restore stderr\n");
        return -1;
    }
    return failed;
}

typedef enum
{
    TEST_HANDOFF_NORMAL,
    TEST_HANDOFF_OPEN_FAILURE,
    TEST_HANDOFF_CLOSE_FAILURE
} TEST_HANDOFF_CASE;

static int test_log_directory_handoff(bool buffered, TEST_HANDOFF_CASE target)
{
    static const char* const aRecords[] = {
        "handoff before\n", "handoff same directory\n", "handoff directory alias\n",
        "handoff unavailable raw\n", "handoff unavailable leveled\n"
    };
    static const char* const bRecords[] = {"handoff replacement\n", "handoff replacement next\n"};
    static const char* const cRecords[] = {"handoff final\n"};
    char dirs[3][256];
    char alias[260];
    char capturePath[512];
    ENT_LOG handle = NULL;
    FILE* capture = NULL;
    int savedFd = -1;
    bool serviceOpen = false;
    int dirCount = 0;
    int batch = 32;
    int failed = 1;
    MSG_ID_T status;

    for(; dirCount < 3; ++dirCount)
        if(make_temp_dir(dirs[dirCount], sizeof(dirs[dirCount])) != 0)
            goto cleanup;
    if(target == TEST_HANDOFF_OPEN_FAILURE)
    {
        /* Capture only our synthetic test output. Begin before starting the
         * worker and restore after it has joined. */
        snprintf(capturePath, sizeof(capturePath), "%s%srollover-stderr.txt", dirs[2], ENT_FILE_SEP);
        if(test_capture_stderr(capturePath, &capture, &savedFd) != 0)
            goto cleanup;
    }
    if(ENT_LogInit() != ENT_SYS_NORMAL)
        goto cleanup;
    serviceOpen = true;
    if(ENT_LogInitHandle(&handle, "Handoff", dirs[0]) != ENT_SYS_NORMAL)
        goto cleanup;

    sFailRollClose = target == TEST_HANDOFF_CLOSE_FAILURE;
    if(buffered && (ENT_LogSetOption(handle, ENT_LOG_FLUSH_BATCH_E, &batch) != ENT_SYS_NORMAL ||
                   ENT_LogSetOption(handle, ENT_LOG_BUFFER_E, &buffered) != ENT_SYS_NORMAL))
        goto cleanup;
    if(test_handoff_record(handle, buffered, true, aRecords[0], ENT_SYS_NORMAL))
        goto cleanup;
    if(target != TEST_HANDOFF_CLOSE_FAILURE)
    {
        TEST_HANDOFF_IO_STATE before, after;
        snprintf(alias, sizeof(alias), "%s%s.", dirs[0], ENT_FILE_SEP);
        if(buffered)
        {
            before = test_handoff_io_state(handle);
            if(expect_true(before.bytes == 0, "initial buffered handoff record must be pending"))
                goto cleanup;
        }
        if(ENT_LogSetOption(handle, ENT_LOG_PATH_E, dirs[0]) != ENT_SYS_NORMAL ||
           test_handoff_record(handle, buffered, false, aRecords[1], ENT_SYS_NORMAL))
            goto cleanup;
        if(buffered)
        {
            after = test_handoff_io_state(handle);
            if(test_handoff_flushed(dirs[0], aRecords[0], before, after))
                goto cleanup;
            before = after;
        }
        if(ENT_LogSetOption(handle, ENT_LOG_PATH_E, alias) != ENT_SYS_NORMAL ||
           test_handoff_record(handle, buffered, true, aRecords[2], ENT_SYS_NORMAL))
            goto cleanup;
        if(buffered && test_handoff_flushed(dirs[0], aRecords[1], before,
                                           test_handoff_io_state(handle)))
            goto cleanup;
    }

    if(ENT_LogSetOption(handle, ENT_LOG_PATH_E, dirs[1]) != ENT_SYS_NORMAL)
        goto cleanup;
    if(target == TEST_HANDOFF_OPEN_FAILURE)
    {
        /* The option was valid when set. Its empty directory is only
         * temporarily unavailable; restoring it must make writes retry. */
        if(test_remove_empty_dir(dirs[1]) != 0 ||
           test_handoff_record(handle, buffered, true, aRecords[3], ENT_LOG_IO_FAILED) ||
           test_handoff_record(handle, buffered, false, aRecords[4], ENT_LOG_IO_FAILED) ||
           test_restore_dir(dirs[1]) != 0)
            goto cleanup;
    }
    if(test_handoff_record(handle, buffered, false, bRecords[0],
                           target == TEST_HANDOFF_CLOSE_FAILURE ? ENT_LOG_IO_FAILED : ENT_SYS_NORMAL) ||
       test_handoff_record(handle, buffered, true, bRecords[1], ENT_SYS_NORMAL) ||
       ENT_LogSetOption(handle, ENT_LOG_PATH_E, dirs[2]) != ENT_SYS_NORMAL ||
       test_handoff_record(handle, buffered, true, cRecords[0], ENT_SYS_NORMAL))
        goto cleanup;
    failed = 0;

cleanup:
    if(handle != NULL)
    {
        status = ENT_LogCloseHandle(handle);
        if(!test_close_completed(status))
            return -1;
        if(!failed)
            failed += expect_true(status == (buffered && target != TEST_HANDOFF_NORMAL ?
                                             ENT_LOG_IO_FAILED : ENT_SYS_NORMAL),
                                  "handoff close must preserve its asynchronous status");
    }
    if(!failed && target == TEST_HANDOFF_CLOSE_FAILURE)
        failed += expect_true(!sFailRollClose, "replacement must close the previous real stream");
    sFailRollClose = false;
    if(serviceOpen && ENT_LogClose() != ENT_SYS_NORMAL)
        return -1;
    if(capture != NULL)
    {
        int result = test_finish_capture(capture, savedFd);
        int matches[2] = {0};
        if(result < 0)
            return -1;
        failed += result;
        failed += test_handoff_read(capturePath, aRecords + 3, 2, matches, true);
        failed += expect_true(matches[0] == 0 && matches[1] == 0,
                              "previous-stream fallback must not also write records to stderr");
        failed += expect_true(remove(capturePath) == 0, "remove captured handoff stderr");
    }
    if(!failed)
    {
        size_t count = target == TEST_HANDOFF_OPEN_FAILURE ? 5 :
                       (target == TEST_HANDOFF_NORMAL ? 3 : 1);
        failed += test_handoff_records(dirs[0], aRecords, count);
        failed += test_handoff_records(dirs[1], bRecords, 2);
        failed += test_handoff_records(dirs[2], cRecords, 1);
    }
    while(dirCount > 0)
    {
        remove_dir_contents(dirs[--dirCount]);
        failed += expect_true(!path_exists(dirs[dirCount]), "remove temporary handoff directory");
    }
    if(!failed)
        printf("PASS directory handoff: %s, %s\n", buffered ? "buffered" : "synchronous",
               target == TEST_HANDOFF_OPEN_FAILURE ? "unavailable destination recovery" :
               (target == TEST_HANDOFF_NORMAL ? "normal rotation" : "old-stream close failure"));
    return failed;
}

#ifdef _WIN32
static int test_log_windows_owner_handoff(bool* dayChanged)
{
    static const char* const aRecords[] = {"owner A before\n", "owner A during sharing failure\n"};
    static const char* const bRecords[] = {"owner B before\n", "owner B still open\n", "owner A after B close\n"};
    char first[256], second[256];
    ENT_LOG a = NULL, b = NULL;
    bool serviceOpen = false;
    int failed = 1;
    MSG_ID_T status;
    TEST_HANDOFF_IO_STATE bState;
    if(make_temp_dir(first, sizeof(first)) != 0) return 1;
    if(make_temp_dir(second, sizeof(second)) != 0)
    {
        remove_dir_contents(first);
        return 1;
    }
    if(ENT_LogInit() != ENT_SYS_NORMAL)
        goto cleanup;
    serviceOpen = true;
    if(ENT_LogInitHandle(&a, "OwnerHandoff", first) != ENT_SYS_NORMAL ||
       ENT_LogInitHandle(&b, "OwnerHandoff", second) != ENT_SYS_NORMAL ||
       test_handoff_record(a, false, true, aRecords[0], ENT_SYS_NORMAL) ||
       test_handoff_record(b, false, true, bRecords[0], ENT_SYS_NORMAL))
        goto cleanup;
    bState = test_handoff_io_state(b);
    if(ENT_LogSetOption(a, ENT_LOG_PATH_E, second) != ENT_SYS_NORMAL)
        goto cleanup;

    /* Both owners are synchronous and called sequentially. B's own stream
     * denies a second writer; A must not mistake B's file for its own. */
    status = ENT_LogWarn(a, "%s", aRecords[1]);
    if(status == ENT_SYS_NORMAL && test_handoff_io_state(a).nextCreate > bState.nextCreate)
    {
        /* The actual target became a different day's file. Retry once with
         * fresh directories rather than accepting an untested conflict. */
        *dayChanged = true;
        failed = 0;
        goto cleanup;
    }
    if(expect_true(status == ENT_LOG_IO_FAILED, "an independently owned file must reject the handoff") ||
       test_handoff_record(b, false, true, bRecords[1], ENT_SYS_NORMAL))
        goto cleanup;
    status = ENT_LogCloseHandle(b);
    if(!test_close_completed(status))
        return -1;
    b = NULL;
    if(expect_true(status == ENT_SYS_NORMAL, "B's owner closes normally") ||
       test_handoff_records(second, bRecords, 2) ||
       test_handoff_record(a, false, true, bRecords[2], ENT_SYS_NORMAL))
        goto cleanup;
    failed = 0;

cleanup:
    if(b != NULL)
    {
        status = ENT_LogCloseHandle(b);
        if(!test_close_completed(status)) return -1;
        failed += expect_true(status == ENT_SYS_NORMAL, "close B's remaining handle");
    }
    if(a != NULL)
    {
        status = ENT_LogCloseHandle(a);
        if(!test_close_completed(status)) return -1;
        failed += expect_true(status == ENT_SYS_NORMAL, "close A's handle normally");
    }
    if(serviceOpen && ENT_LogClose() != ENT_SYS_NORMAL)
        return -1;
    if(!failed && !*dayChanged)
    {
        failed += test_handoff_records(first, aRecords, 2);
        failed += test_handoff_records(second, bRecords, 3);
    }
    remove_dir_contents(first);
    remove_dir_contents(second);
    failed += expect_true(!path_exists(first) && !path_exists(second), "remove owner handoff directories");
    if(!failed && !*dayChanged)
        printf("PASS Windows owner handoff: sharing failure then retry after close\n");
    return failed;
}
#endif

static int test_log_first_open_failure(void)
{
    static const char* const stderrRecords[] = {"handoff first record on stderr\n"};
    static const char* const fileRecords[] = {"handoff first file after recovery\n"};
    char dir[256], captureDir[256], capturePath[512];
    ENT_LOG handle = NULL;
    FILE* capture = NULL;
    int savedFd = -1;
    bool serviceOpen = false;
    int matches = 0;
    int failed = 1;
    if(make_temp_dir(dir, sizeof(dir)) != 0)
        return 1;
    if(make_temp_dir(captureDir, sizeof(captureDir)) != 0)
    {
        remove_dir_contents(dir);
        return 1;
    }
    snprintf(capturePath, sizeof(capturePath), "%s%sfirst-open.txt", captureDir, ENT_FILE_SEP);
    if(ENT_LogInit() != ENT_SYS_NORMAL)
        goto cleanup;
    serviceOpen = true;
    if(ENT_LogInitHandle(&handle, "FirstOpen", dir) != ENT_SYS_NORMAL ||
       test_remove_empty_dir(dir) != 0 ||
       test_capture_stderr(capturePath, &capture, &savedFd) != 0)
        goto cleanup;
    failed = test_handoff_record(handle, false, true, stderrRecords[0], ENT_LOG_IO_FAILED);
    if(!failed && (path_exists(dir) || test_restore_dir(dir) != 0 ||
                   test_handoff_record(handle, false, false, fileRecords[0], ENT_SYS_NORMAL)))
        failed = 1;

cleanup:
    if(handle != NULL)
    {
        MSG_ID_T status = ENT_LogCloseHandle(handle);
        if(!test_close_completed(status))
            return -1;
        failed += expect_true(status == ENT_SYS_NORMAL, "first-open recovery handle closes normally");
    }
    if(serviceOpen && ENT_LogClose() != ENT_SYS_NORMAL)
        return -1;
    if(capture != NULL)
    {
        int result = test_finish_capture(capture, savedFd);
        if(result < 0)
            return -1;
        failed += result;
    }
    if(!failed)
    {
        failed += test_handoff_read(capturePath, stderrRecords, 1, &matches, true);
        failed += expect_true(matches == 1, "first-open failure must write once to stderr");
        failed += test_handoff_records(dir, fileRecords, 1);
    }
    remove_dir_contents(dir);
    remove_dir_contents(captureDir);
    failed += expect_true(!path_exists(dir) && !path_exists(captureDir),
                          "remove temporary first-open directories");
    if(!failed)
        printf("PASS first-open failure: stderr then file recovery\n");
    return failed;
}

static int test_log_directory_handoffs(void)
{
    int failed = 0;
    int result;
    int i;
    for(i = 0; i < 6; ++i)
    {
        result = test_log_directory_handoff((i & 1) != 0, (TEST_HANDOFF_CASE)(i / 2));
        if(result < 0)
            return -1;
        failed += result;
    }
    result = test_log_first_open_failure();
    if(result < 0) return -1;
    failed += result;
#ifdef _WIN32
    {
        bool dayChanged = false;
        result = test_log_windows_owner_handoff(&dayChanged);
        if(result == 0 && dayChanged)
        {
            dayChanged = false;
            result = test_log_windows_owner_handoff(&dayChanged);
        }
        if(result < 0) return -1;
        failed += result;
        failed += expect_true(!dayChanged, "exercise the same-day owner sharing conflict");
    }
#endif
    return failed;
}

int main(int argc, char** argv)
{
    int failures = 0;
    int registryFailures;
    int handoffFailures;

    if(argc == 2 && strcmp(argv[1], "--path-close-contract") == 0)
    {
        return test_log_path_close_contract() ? EXIT_FAILURE : EXIT_SUCCESS;
    }
    if(argc == 2 && strcmp(argv[1], "--service-registry-order") == 0)
    {
        return test_log_service_registration_order() ? EXIT_FAILURE : EXIT_SUCCESS;
    }
    if(argc == 2 && strcmp(argv[1], "--directory-handoff") == 0)
    {
        return test_log_directory_handoffs() ? EXIT_FAILURE : EXIT_SUCCESS;
    }
    if(argc != 1)
    {
        return EXIT_FAILURE;
    }
    /* Do not run further fixtures after an unexpected close disposition. */
    failures = test_log_path_close_contract();
    if(failures < 0)
    {
        return EXIT_FAILURE;
    }
    registryFailures = test_log_service_registration_order();
    if(registryFailures < 0)
    {
        return EXIT_FAILURE;
    }
    failures += registryFailures;
    handoffFailures = test_log_directory_handoffs();
    if(handoffFailures < 0)
    {
        return EXIT_FAILURE;
    }
    failures += handoffFailures;

    failures += test_log_rejects_uninitialized_calls();
    failures += test_ctx_completed_io_error_releases_context();
    failures += test_ctx_retryable_close_preserves_owner_slot();
#ifndef _WIN32
    failures += test_ctx_init_reserves_ownership();
#endif
    failures += test_log_close_service_boundaries();
    failures += test_log_close_error_reports_completed_disposition();
    failures += test_explicit_context_isolated_from_default();
    failures += test_log_service_close_rejects_live_empty_context();
    failures += test_log_ctx_close_auto_closes_owned_handle();
    failures += test_log_ctx_rejects_wrong_handle();
    failures += test_log_ctx_empty_ctx_rejects_foreign_handle_close();
    failures += test_log_ctx_empty_ctx_rejects_foreign_set_option_and_write();
    failures += test_default_log_handle_lifecycle();
    failures += test_default_handle_close_boundaries();
    failures += test_log_service_close_rejects_live_handle();
    failures += test_log_close_handle_blocks_until_active_writer_released();
    failures += test_log_ctx_close_rejects_concurrent_second_close();
    failures += test_log_ctx_close_race_after_reclamation();
    failures += test_log_close_rejects_invalid_handle();
    failures += test_log_set_option_validates_arguments();
    failures += test_concurrent_buffer_enable_starts_one_worker();
    failures += test_log_level_updates_are_safe_during_writes();
    failures += test_log_path_option_trims_trailing_separator_and_writes_file();
    failures += test_log_file_name_rejects_truncation();
    failures += test_rollover_failure_keeps_record_in_current_stream();
    failures += test_log_path_change_after_open_switches_files();
#if defined(__linux__)
    failures += test_calendar_midnight_handles_dst();
#endif
    failures += test_log_level_filters_debug_messages();
    failures += test_log_close_handle_waits_for_active_writers();
    failures += test_buffered_log_close_flushes_queued_messages();
    failures += test_buffered_log_rejects_over_capacity_and_reports_stats();
    failures += test_buffered_log_interval_zero_flushes_on_close();
    failures += test_buffered_log_flush_interval_writes_without_close();
#if defined(__linux__)
    failures += test_closing_buffered_handle_does_not_block_other_handles();
    failures += test_failed_force_flush_preserves_pending_count();
#endif

    if(failures != 0)
    {
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}

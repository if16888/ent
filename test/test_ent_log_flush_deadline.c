#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <Windows.h>
#include <direct.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include "ent_log.h"
#include "ient_comm.h"
#include "ient_runtime.h"
#include "ient_log.h"
#include "log_flush_observe.h"

ENT_CTX gEntCtx;

ENT_CTX* iENT_RuntimeActiveCtx(void)
{
    return &gEntCtx;
}

static int expect_true(int condition, const char* message)
{
    if(!condition)
    {
        fprintf(stderr, "%s\n", message);
        return 1;
    }
    return 0;
}

static long long now_ms(void)
{
    return iENT_LogNowMs();
}

static void sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000U);
#endif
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
    if(GetTempFileNameA(tempPath, "elf", 0, tempFile) == 0)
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
    const char* templateStr = "/tmp/ent_log_flush_deadline_XXXXXX";
    if(size < strlen(templateStr) + 1)
    {
        return -1;
    }
    snprintf(buffer, size, "%s", templateStr);
    return mkdtemp(buffer) == NULL ? -1 : 0;
#endif
}

static void format_log_file_path(char* buffer, size_t size, const char* dir, const char* moduleName)
{
    time_t now = time(NULL);
    struct tm nowTm;
#ifdef _WIN32
    localtime_s(&nowTm, &now);
    snprintf(buffer,
             size,
             "%s\\%s_%04d%02d%02d.log",
             dir,
             moduleName,
             nowTm.tm_year + 1900,
             nowTm.tm_mon + 1,
             nowTm.tm_mday);
#else
    localtime_r(&now, &nowTm);
    snprintf(buffer,
             size,
             "%s/%s_%04d%02d%02d.log",
             dir,
             moduleName,
             nowTm.tm_year + 1900,
             nowTm.tm_mon + 1,
             nowTm.tm_mday);
#endif
}

/* Only this direct-source fixture defines the worker observation hooks.
 * A wait notification is made under cs, before the atomic wait/unlock.
 * The due gate runs with neither the queue lock nor the I/O lock held. */
#ifdef _WIN32
typedef volatile LONG TEST_FLAG;
#else
typedef volatile int TEST_FLAG;
#endif

static TEST_FLAG sPendingWait;
static TEST_FLAG sHoldDue;
static TEST_FLAG sDueReached;
static TEST_FLAG sReleaseDue;
static TEST_FLAG sGateTimedOut;

#define FLUSH_DEADLINE_MS 1000

void iENT_LogTestBeforeWait(int pendingFlushes)
{
    if(pendingFlushes > 0)
    {
        iENT_LogFastFlagSet(&sPendingWait, 1);
    }
}

void iENT_LogTestBeforeTimedFlush(void)
{
    if(iENT_LogFastFlagGet(&sHoldDue))
    {
        long long startMs = now_ms();
        iENT_LogFastFlagSet(&sDueReached, 1);
        while(!iENT_LogFastFlagGet(&sReleaseDue))
        {
            if(now_ms() - startMs > 5000)
            {
                iENT_LogFastFlagSet(&sGateTimedOut, 1);
                break;
            }
            sleep_ms(1);
        }
    }
}

static void reset_hooks(void)
{
    iENT_LogFastFlagSet(&sPendingWait, 0);
    iENT_LogFastFlagSet(&sHoldDue, 0);
    iENT_LogFastFlagSet(&sDueReached, 0);
    iENT_LogFastFlagSet(&sReleaseDue, 0);
    iENT_LogFastFlagSet(&sGateTimedOut, 0);
}

static int wait_flag(const TEST_FLAG* flag)
{
    long long startMs = now_ms();
    do
    {
        if(iENT_LogFastFlagGet(flag))
        {
            return now_ms() - startMs <= FLUSH_DEADLINE_MS;
        }
        sleep_ms(5);
    } while(now_ms() - startMs <= FLUSH_DEADLINE_MS);
    return 0;
}

static int wait_after_anchor(long long anchor)
{
    long long startMs = now_ms();
    while(now_ms() <= anchor && now_ms() - startMs <= FLUSH_DEADLINE_MS)
    {
        sleep_ms(5);
    }
    return now_ms() > anchor;
}

typedef struct
{
    int pending;
    size_t queued;
    long long anchor;
    long long bytes;
} TEST_FLUSH_STATE;

static TEST_FLUSH_STATE observe(ENT_LOG handle)
{
    ENT_LOG_CTX_INTERNAL* log = (ENT_LOG_CTX_INTERNAL*)handle;
    TEST_FLUSH_STATE state;

    iENT_LogIoLock(log);
#ifdef _WIN32
    EnterCriticalSection(&log->cs);
#else
    pthread_mutex_lock(&log->cs);
#endif
    state.pending = log->pendingFlushes;
    state.queued = log->bufferQueuedBytes;
    state.anchor = log->lastFlushMs;
#ifdef _WIN32
    LeaveCriticalSection(&log->cs);
#else
    pthread_mutex_unlock(&log->cs);
#endif
    state.bytes = iTestLogFileBytes(log->logFp);
    iENT_LogIoUnlock(log);
    return state;
}

static int contains_once(const char* contents, const char* token)
{
    const char* first = strstr(contents, token);
    return first != NULL && strstr(first + strlen(token), token) == NULL;
}

/* Read the independent file, never flush or seek the writer. */
static int read_records(const char* path, const char* first, const char* second,
                        long long expectedBytes)
{
    FILE* fp = ENT_FOpen(path, "rb");
    char contents[2048];
    size_t bytes;
    int ok;

    if(fp == NULL)
    {
        return 0;
    }
    bytes = fread(contents, 1, sizeof(contents) - 1, fp);
    contents[bytes] = '\0';
    ok = bytes > 0 && feof(fp) && !ferror(fp) &&
         (expectedBytes < 0 || (long long)bytes == expectedBytes) &&
         contains_once(contents, first) &&
         (second == NULL || contains_once(contents, second));
    fclose(fp);
    return ok;
}

static int wait_flushed(ENT_LOG handle, const char* path, const char* first,
                        const char* second, long long startMs, long long* visibleBytes)
{
    do
    {
        TEST_FLUSH_STATE state = observe(handle);
        if(state.pending == 0 && state.queued == 0 && state.bytes > 0)
        {
#ifdef _WIN32
            /* Production fopen_s does not guarantee shared readers. The
             * open writer's OS file length proves bytes left stdio; verify
             * the same byte length and each record marker after close. */
            (void)path;
            (void)first;
            (void)second;
#else
            if(!read_records(path, first, second, state.bytes))
            {
                sleep_ms(5);
                continue;
            }
#endif
            *visibleBytes = state.bytes;
            return now_ms() - startMs <= FLUSH_DEADLINE_MS;
        }
        sleep_ms(5);
    } while(now_ms() - startMs <= FLUSH_DEADLINE_MS);
    return 0;
}

typedef enum
{
    TEST_INITIAL,
    TEST_INTERVAL,
    TEST_REPEAT,
    TEST_REPLACE_DUE
} TEST_FLUSH_MODE;

static int test_flush(const char* name, TEST_FLUSH_MODE mode,
                      int oldInterval, int replacement)
{
    ENT_LOG handle = NULL;
    ENT_LOG_LEV_E level = LOG_LEV_INFO_E;
    bool buffered = true;
    bool service = false;
    int batch = mode == TEST_REPEAT ? 2 : 10000;
    int interval = 20;
    int failed = 0;
    long long visibleBytes = -1;
    long long flushStartMs;
    const char* first = NULL;
    const char* second = NULL;
    char dir[256];
    char path[512];
    char msgA[96];
    char msgB[96];
    TEST_FLUSH_STATE before;
    TEST_FLUSH_STATE after;

    printf("Flush case: %s\n", name);
    fflush(stdout);
    reset_hooks();
    if(make_temp_dir(dir, sizeof(dir)) != 0)
    {
        fprintf(stderr, "failed to create temporary log directory\n");
        return 1;
    }
    format_log_file_path(path, sizeof(path), dir, "FlushDeadlineModule");
    snprintf(msgA, sizeof(msgA), "flush record A %s", name);
    snprintf(msgB, sizeof(msgB), "flush record B %s", name);

    if(expect_true(ENT_LogInit() == ENT_SYS_NORMAL, "initialize log service"))
    {
        failed = 1;
        goto cleanup;
    }
    service = true;
    if(expect_true(ENT_LogInitHandle(&handle, "FlushDeadlineModule", dir) == ENT_SYS_NORMAL,
                   "create test log handle") ||
       expect_true(ENT_LogSetOption(handle, ENT_LOG_LEVEL_E, &level) == ENT_SYS_NORMAL,
                   "enable INFO records") ||
       expect_true(ENT_LogSetOption(handle, ENT_LOG_FLUSH_BATCH_E, &batch) == ENT_SYS_NORMAL,
                   "set flush batch") ||
       expect_true(ENT_LogSetOption(handle, ENT_LOG_FLUSH_INTERVAL_E, &oldInterval) == ENT_SYS_NORMAL,
                   "set initial interval") ||
       expect_true(ENT_LogSetOption(handle, ENT_LOG_BUFFER_E, &buffered) == ENT_SYS_NORMAL,
                   "enable buffer"))
    {
        failed = 1;
        goto cleanup;
    }
    flushStartMs = now_ms();
    if(expect_true(ENT_LogPrint(handle, "%s\n", msgA) == ENT_SYS_NORMAL,
                   "accept first record"))
    {
        failed = 1;
        goto cleanup;
    }
    first = msgA;

    if(mode != TEST_INITIAL)
    {
        if(expect_true(wait_flag(&sPendingWait),
                       "worker must reach the old wait with a pending record"))
        {
            failed = 1;
            goto cleanup;
        }
        before = observe(handle);
        if(expect_true(before.pending == 1 && before.queued == 0 && before.bytes == 0,
                       "one record must be written to stdio but not yet flushed"))
        {
            failed = 1;
            goto cleanup;
        }

        if(mode == TEST_INTERVAL && oldInterval > 0)
        {
            /* Preserve the existing same-value interval reset contract. */
            if(expect_true(wait_after_anchor(before.anchor), "advance past the old interval anchor"))
            {
                failed = 1;
                goto cleanup;
            }
            iENT_LogFastFlagSet(&sPendingWait, 0);
            if(expect_true(ENT_LogSetOption(handle, ENT_LOG_FLUSH_INTERVAL_E, &oldInterval) == ENT_SYS_NORMAL,
                           "repeat the long interval") ||
               expect_true(wait_flag(&sPendingWait), "worker must observe the refreshed long deadline"))
            {
                failed = 1;
                goto cleanup;
            }
            after = observe(handle);
            if(expect_true(after.pending == before.pending && after.anchor > before.anchor && after.bytes == 0,
                           "same interval must restart the deadline without dropping pending records"))
            {
                failed = 1;
                goto cleanup;
            }
        }

        if(mode == TEST_REPEAT)
        {
            /* Distinguish an accidental reset even on coarse Windows clocks. */
            if(expect_true(wait_after_anchor(before.anchor), "advance past the old flush anchor") ||
               expect_true(ENT_LogSetOption(handle, ENT_LOG_BUFFER_E, &buffered) == ENT_SYS_NORMAL,
                           "repeat buffer enable"))
            {
                failed = 1;
                goto cleanup;
            }
            after = observe(handle);
            failed += expect_true(after.pending == before.pending && after.anchor == before.anchor,
                                  "repeat BUFFER=true must preserve the pending count and anchor");
            flushStartMs = now_ms();
            if(expect_true(ENT_LogPrint(handle, "%s\n", msgB) == ENT_SYS_NORMAL,
                           "accept second record"))
            {
                failed = 1;
                goto cleanup;
            }
            second = msgB;
        }
        else
        {
            if(mode == TEST_REPLACE_DUE)
            {
                iENT_LogFastFlagSet(&sHoldDue, 1);
            }
            flushStartMs = now_ms();
            if(expect_true(ENT_LogSetOption(handle, ENT_LOG_FLUSH_INTERVAL_E, &interval) == ENT_SYS_NORMAL,
                           "set runtime flush interval to 20 ms"))
            {
                failed = 1;
                goto cleanup;
            }
            if(mode == TEST_REPLACE_DUE)
            {
                if(expect_true(wait_flag(&sDueReached),
                               "worker must reach timed flush after interval update") ||
                   expect_true(ENT_LogSetOption(handle, ENT_LOG_FLUSH_INTERVAL_E, &replacement) == ENT_SYS_NORMAL,
                               "replace interval while old due decision is paused"))
                {
                    failed = 1;
                    goto cleanup;
                }
                iENT_LogFastFlagSet(&sPendingWait, 0);
                iENT_LogFastFlagSet(&sHoldDue, 0);
                iENT_LogFastFlagSet(&sReleaseDue, 1);
                if(expect_true(wait_flag(&sPendingWait),
                               "worker must re-enter the new wait without an obsolete flush"))
                {
                    failed = 1;
                    goto cleanup;
                }
                after = observe(handle);
                if(expect_true(after.pending == 1 && after.queued == 0 && after.bytes == 0,
                               "a replaced deadline must leave the record pending"))
                {
                    failed = 1;
                    goto cleanup;
                }
                flushStartMs = now_ms();
                if(expect_true(ENT_LogSetOption(handle, ENT_LOG_FLUSH_INTERVAL_E, &interval) == ENT_SYS_NORMAL,
                               "restore the short flush interval"))
                {
                    failed = 1;
                    goto cleanup;
                }
            }
        }
    }

    failed += expect_true(wait_flushed(handle, path, first, second, flushStartMs, &visibleBytes),
                          "accepted records must reach the file before close within the deadline");

cleanup:
    iENT_LogFastFlagSet(&sHoldDue, 0);
    iENT_LogFastFlagSet(&sReleaseDue, 1);
    if(handle != NULL)
    {
        failed += expect_true(ENT_LogCloseHandle(handle) == ENT_SYS_NORMAL, "close test handle");
    }
    if(service)
    {
        failed += expect_true(ENT_LogClose() == ENT_SYS_NORMAL, "close log service");
    }
    if(first != NULL)
    {
        failed += expect_true(read_records(path, first, second, visibleBytes),
                              "closed log must contain each accepted record once at the observed byte length");
    }
    failed += expect_true(!iENT_LogFastFlagGet(&sGateTimedOut), "test due gate timed out");
    if(!failed)
    {
        printf("PASS %s: pre-close bytes=%lld, accepted records=%d\n",
               name, visibleBytes, second == NULL ? 1 : 2);
    }
    remove_dir_contents(dir);
    return failed != 0;
}

int main(void)
{
    int failed = 0;

    failed += test_flush("configured-20", TEST_INITIAL, 20, 0);
    failed += test_flush("zero-to-20", TEST_INTERVAL, 0, 0);
    failed += test_flush("long-to-20", TEST_INTERVAL, 60000, 0);
    failed += test_flush("repeat-buffer-batch", TEST_REPEAT, 0, 0);
    failed += test_flush("replace-due-with-zero", TEST_REPLACE_DUE, 0, 0);
    failed += test_flush("replace-due-with-long", TEST_REPLACE_DUE, 0, 60000);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

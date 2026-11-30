/*-----------------------------------------------------------------------------
 *   Copyright 2019 Fei Li
 *
 *   Licensed under the Apache License, Version 2.0 (the "License");
 *   you may not use this file except in compliance with the License.
 *   You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 *-----------------------------------------------------------------------------
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>
#include "ient_comm.h"
#ifdef _WIN32
#include <errno.h>
#include <io.h>
#include <sys/timeb.h>
#include <windows.h>
#include <tchar.h>
#include <limits.h>
#else
#include <pthread.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#include <limits.h>
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#include "ent_log.h"
#include "ient_log.h"

static const char* sLogLevelStr[] = {
    "FATAL",
    "ERROR",
    "WARN",
    "INFO",
    "DEBUG"
};

/* Local calendar arithmetic, not a fixed 86400-second interval. DST
 * transitions can make one calendar day 23 or 25 hours. */
static time_t iENT_LogNextMidnight(time_t nowTime)
{
    struct tm tomorrow;
#ifdef _WIN32
    if(localtime_s(&tomorrow, &nowTime) != 0) return (time_t)-1;
#else
    if(localtime_r(&nowTime, &tomorrow) == NULL) return (time_t)-1;
#endif
    tomorrow.tm_hour = 0;
    tomorrow.tm_min = 0;
    tomorrow.tm_sec = 0;
    tomorrow.tm_mday++;
    tomorrow.tm_isdst = -1;
    return mktime(&tomorrow);
}

#ifdef ENT_LOG_TEST_HOOKS
time_t ENT_LogTestNextMidnight(time_t nowTime)
{
    return iENT_LogNextMidnight(nowTime);
}
#endif

/* Never open/delete a silently truncated filename: a clipped suffix could
 * refer to a different file than the caller requested. */
static MSG_ID_T iENT_LogBuildFileName(char* output,
                                      size_t outputSize,
                                      const char* logPath,
                                      const char* moduleName,
                                      const char* dayStr)
{
    int length;
    if(output == NULL || outputSize == 0 || moduleName == NULL || dayStr == NULL)
        return ENT_LOG_BAD_ARGUMENT;

    if(logPath == NULL)
        length = snprintf(output, outputSize, "%s_%s.log", moduleName, dayStr);
    else
        length = snprintf(output, outputSize, "%s%s%s_%s.log", logPath, ENT_FILE_SEP, moduleName, dayStr);

    if(length < 0 || (size_t)length >= outputSize)
    {
        output[0] = '\0';
        return ENT_LOG_PATH_FAILED;
    }
    return ENT_SYS_NORMAL;
}

#ifdef ENT_LOG_TEST_HOOKS
MSG_ID_T ENT_LogTestBuildFileName(char* output,
                                  size_t outputSize,
                                  const char* logPath,
                                  const char* moduleName,
                                  const char* dayStr)
{
    return iENT_LogBuildFileName(output, outputSize, logPath, moduleName, dayStr);
}
#endif

#ifdef _WIN32
/* fopen_s does not share its file. A repeated path setting (including an
 * alias of the same file) can therefore conflict with our own stream. Only
 * reuse that stream when the two native handles identify the same file. */
static bool iENT_LogSameFile(FILE* fp, const char* fileName)
{
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x0602
    static const BYTE emptyId[16] = {0};
    FILE_ID_INFO oldInfo, newInfo;
    HANDLE oldHandle = (HANDLE)_get_osfhandle(_fileno(fp));
    HANDLE newHandle;
    bool same = false;

    if(oldHandle == INVALID_HANDLE_VALUE ||
       !GetFileInformationByHandleEx(oldHandle, FileIdInfo, &oldInfo, (DWORD)sizeof(oldInfo)) ||
       memcmp(oldInfo.FileId.Identifier, emptyId, sizeof(emptyId)) == 0)
        return false;
    newHandle = CreateFileA(fileName, 0,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if(newHandle == INVALID_HANDLE_VALUE)
        return false;
    if(GetFileInformationByHandleEx(newHandle, FileIdInfo, &newInfo, (DWORD)sizeof(newInfo)))
    {
        same = oldInfo.VolumeSerialNumber == newInfo.VolumeSerialNumber &&
               memcmp(oldInfo.FileId.Identifier, newInfo.FileId.Identifier,
                      sizeof(oldInfo.FileId.Identifier)) == 0;
    }
    return CloseHandle(newHandle) && same;
#else
    /* Older SDK targets do not expose FileIdInfo. A 64-bit file index
     * is not sufficient on every filesystem (notably ReFS). */
    (void)fp;
    (void)fileName;
    return false;
#endif
}
#endif

static MSG_ID_T iENT_LogRollCheck(ENT_LOG logHandle, time_t nowTime)
{
    ENT_LOG_CTX_INTERNAL* log = (ENT_LOG_CTX_INTERNAL*)logHandle;
    const static char* tmFormat = "%Y%m%d";
    char dayStr[9];
    char fileName[PATH_MAX];
    struct tm nowTm;
    time_t nextMidnight;
    FILE* newFp;
    MSG_ID_T sts = ENT_SYS_NORMAL;
#if defined(_WIN32) && defined(_MSC_VER)
    bool dosErrorCleared;
#endif

    if(log == NULL)
    {
        log = iENT_LogDefaultCtx();
    }

    if(log->nextCreate > nowTime)
        return ENT_LOG_NON_FATAL;

#ifdef ENT_LOG_TEST_HOOKS
    {
        extern bool iENT_LogTestFailRollCheck(void);
        if(iENT_LogTestFailRollCheck())
        {
            /* Keep the current stream open: the caller must still receive the
             * message through the fallback write path. */
            return ENT_LOG_PATH_FAILED;
        }
    }
#endif

    /* Recompute from the message's current local date on *every* rollover.
     * Missing multiple days and the exact midnight boundary are equivalent. */
#ifdef _WIN32
    if(localtime_s(&nowTm, &nowTime) != 0) return ENT_LOG_IO_FAILED;
#else
    if(localtime_r(&nowTime, &nowTm) == NULL) return ENT_LOG_IO_FAILED;
#endif
    if(strftime(dayStr, sizeof(dayStr), tmFormat, &nowTm) == 0)
        return ENT_LOG_IO_FAILED;
    nextMidnight = iENT_LogNextMidnight(nowTime);
    if(nextMidnight == (time_t)-1 || nextMidnight <= nowTime)
    {
        return ENT_LOG_IO_FAILED;
    }

    /* Validate before closing the active stream; failed rollover is retryable. */
    if(iENT_LogBuildFileName(fileName, sizeof(fileName),
                             log->logPath, log->moduleName, dayStr) < 0)
        return ENT_LOG_PATH_FAILED;

    /* Keep the old stream and boundary until opening its replacement
     * succeeds. An unavailable destination must remain retryable. */
#ifdef _WIN32
#ifdef _MSC_VER
    dosErrorCleared = _set_doserrno(0) == 0;
#else
    _doserrno = 0;
#endif
#endif
    newFp = ENT_FOpen(fileName, "a");
    if(newFp == NULL)
    {
#ifdef _WIN32
#ifdef _MSC_VER
        unsigned long openError = 0;
        if(!dosErrorCleared || _get_doserrno(&openError) != 0)
            openError = 0;
#else
        unsigned long openError = _doserrno;
#endif
        if(openError == ERROR_SHARING_VIOLATION && log->logFp != NULL &&
           iENT_LogSameFile(log->logFp, fileName))
        {
            /* Preserve the flush previously performed by closing the file,
             * without changing the stream's existing flush bookkeeping. */
            if(fflush(log->logFp) != 0)
                return ENT_LOG_IO_FAILED;
        }
        else
#endif
        {
            fprintf(stderr, "Func [%s] Line [%d],The file %s  was not opened\n", "iENT_LogRollCheck", __LINE__, fileName);
            return ENT_LOG_IO_FAILED;
        }
    }
    else
    {
        if(log->logFp != NULL)
        {
            int closeResult = fclose(log->logFp);
#ifdef ENT_LOG_TEST_HOOKS
            {
                extern bool iENT_LogTestFailRollClose(void);
                if(iENT_LogTestFailRollClose())
                    closeResult = EOF;
            }
#endif
            /* fclose consumes the old stream even on failure. Keep the new
             * one and report the close error while writing to it. */
            if(closeResult != 0)
                sts = ENT_LOG_IO_FAILED;
        }
        setvbuf(newFp, NULL, _IOFBF, 64 * 1024);
        log->logFp = newFp;
    }
    log->nextCreate = nextMidnight;

    if(log->maxNum > 0)
    {
        time_t deleteTime;
        /* Retain by local calendar dates rather than fixed seconds. */
        nowTm.tm_hour = 0;
        nowTm.tm_min = 0;
        nowTm.tm_sec = 0;
        nowTm.tm_mday -= log->maxNum;
        nowTm.tm_isdst = -1;
        deleteTime = mktime(&nowTm);
        if(deleteTime == (time_t)-1)
        {
            return sts; /* Could not derive an old date. */
        }
#ifdef _WIN32
        if(localtime_s(&nowTm, &deleteTime) != 0)
#else
        if(localtime_r(&deleteTime, &nowTm) == NULL)
#endif
            return sts < 0 ? sts : ENT_LOG_IO_FAILED;
        if(strftime(dayStr, sizeof(dayStr), tmFormat, &nowTm) == 0)
            return sts < 0 ? sts : ENT_LOG_IO_FAILED;
        if(iENT_LogBuildFileName(fileName, sizeof(fileName),
                                 log->logPath, log->moduleName, dayStr) < 0)
            return sts < 0 ? sts : ENT_LOG_PATH_FAILED;
#ifdef _WIN32
        DeleteFileA(fileName);
#else
        unlink(fileName);
#endif
    }

    return sts;
}

MSG_ID_T iENT_LogFormatMessage(const char* format,
                               va_list va_args,
                               char* stackBuf,
                               size_t stackBufLen,
                               char** msgBuf,
                               size_t* msgLen)
{
    int requiredLen = 0;
    int writeLen = 0;
    va_list writeArgs;
    char* targetBuf = stackBuf;

    if(format == NULL || stackBuf == NULL || stackBufLen == 0 || msgBuf == NULL || msgLen == NULL)
    {
        return ENT_LOG_BAD_ARGUMENT;
    }

    va_copy(writeArgs, va_args);
    writeLen = vsnprintf(stackBuf, stackBufLen, format, writeArgs);
    va_end(writeArgs);
    if(writeLen >= 0 && (size_t)writeLen < stackBufLen)
    {
        *msgBuf = stackBuf;
        *msgLen = (size_t)writeLen;
        return ENT_SYS_NORMAL;
    }

    if(writeLen >= 0)
    {
        requiredLen = writeLen;
    }
    else
    {
#ifdef _WIN32
        va_list sizeArgs;
        va_copy(sizeArgs, va_args);
        requiredLen = _vscprintf(format, sizeArgs);
        va_end(sizeArgs);
#else
        return ENT_LOG_FORMAT_FAILED;
#endif
    }

    if(requiredLen < 0)
    {
        return ENT_LOG_FORMAT_FAILED;
    }

    if((size_t)requiredLen + 1 > stackBufLen)
    {
        targetBuf = (char*)malloc((size_t)requiredLen + 1);
        if(targetBuf == NULL)
        {
            return ENT_LOG_ALLOC_FAILED;
        }
    }

    va_copy(writeArgs, va_args);
    if(vsnprintf(targetBuf, (size_t)requiredLen + 1, format, writeArgs) < 0)
    {
        va_end(writeArgs);
        if(targetBuf != stackBuf)
        {
            free(targetBuf);
        }
        return ENT_LOG_FORMAT_FAILED;
    }
    va_end(writeArgs);

    *msgBuf = targetBuf;
    *msgLen = (size_t)requiredLen;
    return ENT_SYS_NORMAL;
}

MSG_ID_T iENT_LogFlushMaybe(ENT_LOG_CTX_INTERNAL* log, FILE* fp, bool forceFlush)
{
    long long nowMs = 0;
    int flushBatch = 0;
    int flushIntervalMs = 0;
    int pendingFlushes = 0;
    long long lastFlushMs = 0;
    bool isBuffer = false;
    bool shouldFlush = false;

    if(log == NULL || fp == NULL)
    {
        return ENT_LOG_BAD_ARGUMENT;
    }

    nowMs = iENT_LogNowMs();
#ifdef _WIN32
    EnterCriticalSection(&log->cs);
#else
    pthread_mutex_lock(&log->cs);
#endif
    flushBatch = log->flushBatch > 0 ? log->flushBatch : 256;
    flushIntervalMs = log->flushIntervalMs;
    isBuffer = log->isBuffer;
    lastFlushMs = log->lastFlushMs;
    if(!forceFlush && isBuffer)
    {
        if(log->pendingFlushes < INT_MAX)
        {
            log->pendingFlushes++;
        }
        if(log->lastFlushMs == 0)
        {
            log->lastFlushMs = nowMs;
            lastFlushMs = nowMs;
        }
        pendingFlushes = log->pendingFlushes;
        shouldFlush = pendingFlushes >= flushBatch ||
                      (flushIntervalMs > 0 && nowMs - lastFlushMs >= (long long)flushIntervalMs);
    }
#ifdef _WIN32
    LeaveCriticalSection(&log->cs);
#else
    pthread_mutex_unlock(&log->cs);
#endif

    if(forceFlush || !isBuffer || shouldFlush)
    {
        if(fflush(fp) != 0)
        {
#ifdef _WIN32
            EnterCriticalSection(&log->cs);
#else
            pthread_mutex_lock(&log->cs);
#endif
            if(isBuffer)
            {
                /* Keep pending work, but delay the next timed retry. */
                log->lastFlushMs = nowMs;
            }
#ifdef _WIN32
            LeaveCriticalSection(&log->cs);
#else
            pthread_mutex_unlock(&log->cs);
#endif
            return ENT_LOG_IO_FAILED;
        }
#ifdef _WIN32
        EnterCriticalSection(&log->cs);
#else
        pthread_mutex_lock(&log->cs);
#endif
        log->pendingFlushes = 0;
        log->lastFlushMs = nowMs;
#ifdef _WIN32
        LeaveCriticalSection(&log->cs);
#else
        pthread_mutex_unlock(&log->cs);
#endif
    }

    return ENT_SYS_NORMAL;
}

void iENT_LogIoLock(ENT_LOG_CTX_INTERNAL* log)
{
#ifdef _WIN32
    EnterCriticalSection(&log->ioCs);
#else
    pthread_mutex_lock(&log->ioCs);
#endif
}

void iENT_LogIoUnlock(ENT_LOG_CTX_INTERNAL* log)
{
#ifdef _WIN32
    LeaveCriticalSection(&log->ioCs);
#else
    pthread_mutex_unlock(&log->ioCs);
#endif
}

/* Same acquire-only read contract as iENT_LogStateGet (see ent_log_core.c):
 * TSO targets are safe; review the pairing before a weakly ordered ISA. */
int iENT_LogFastFlagGet(
#ifdef _WIN32
    const volatile LONG* flag
#else
    const volatile int* flag
#endif
)
{
#ifdef _WIN32
    return InterlockedCompareExchange((volatile LONG*)flag, 0, 0) != 0;
#else
    return __atomic_load_n(flag, __ATOMIC_ACQUIRE) != 0;
#endif
}

void iENT_LogFastFlagSet(
#ifdef _WIN32
    volatile LONG* flag,
#else
    volatile int* flag,
#endif
    int value)
{
#ifdef _WIN32
    InterlockedExchange(flag, value ? 1 : 0);
#else
    __sync_lock_test_and_set(flag, value ? 1 : 0);
#endif
}

ENT_LOG_LEV_E iENT_LogLevelGet(const ENT_LOG_CTX_INTERNAL* log)
{
#ifdef _WIN32
    return (ENT_LOG_LEV_E)InterlockedCompareExchange((volatile LONG*)&log->logLevelFast, 0, 0);
#else
    return (ENT_LOG_LEV_E)__atomic_load_n(&log->logLevelFast, __ATOMIC_ACQUIRE);
#endif
}

void iENT_LogLevelSet(ENT_LOG_CTX_INTERNAL* log, ENT_LOG_LEV_E level)
{
#ifdef _WIN32
    InterlockedExchange(&log->logLevelFast, (LONG)level);
#else
    __sync_lock_test_and_set(&log->logLevelFast, (int)level);
#endif
}

long long iENT_LogNowMs(void)
{
#ifdef _WIN32
    return (long long)GetTickCount64();
#else
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
    {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        return (long long)tv.tv_sec * 1000LL + (long long)tv.tv_usec / 1000LL;
    }
    return (long long)ts.tv_sec * 1000LL + (long long)ts.tv_nsec / 1000000LL;
#endif
}

bool iENT_LogBufferReady(const ENT_LOG_CTX_INTERNAL* log)
{
    return log != NULL && log->isBuffer && log->bufferThreadStarted && !log->bufferThreadStop;
}

ENT_LOG_MSG_NODE* iENT_LogAllocNode(size_t msgCap, bool pooled)
{
    ENT_LOG_MSG_NODE* node = NULL;
    size_t allocSize = sizeof(ENT_LOG_MSG_NODE) + msgCap;

    node = (ENT_LOG_MSG_NODE*)malloc(allocSize);
    if(node == NULL)
    {
        return NULL;
    }

    node->next = NULL;
    node->rollTime = 0;
    node->msgLen = 0;
    node->msgCap = msgCap;
    node->forceFlush = false;
    node->pooled = pooled;
    node->msg[0] = '\0';
    return node;
}

void iENT_LogFreePoolNodes(ENT_LOG_CTX_INTERNAL* log)
{
    ENT_LOG_MSG_NODE* node = NULL;
    ENT_LOG_MSG_NODE* next = NULL;

    if(log == NULL)
    {
        return;
    }

    node = log->poolFreeHead;
    log->poolFreeHead = NULL;
    log->poolFreeCount = 0;
    while(node != NULL)
    {
        next = node->next;
        free(node);
        node = next;
    }
}

MSG_ID_T iENT_LogFormatPrefix(ENT_LOG_LEV_E logLevel,
                              char* prefixBuf,
                              size_t prefixBufLen,
                              size_t* prefixLen,
                              time_t* rollTime)
{
    int writeLen = 0;
#ifdef _WIN32
    struct _timeb nowTmb;
    struct tm nowTm;

    if(prefixBuf == NULL || prefixLen == NULL || rollTime == NULL)
    {
        return ENT_LOG_BAD_ARGUMENT;
    }

    ENT_FTime64(&nowTmb);
    *rollTime = nowTmb.time;
    localtime_s(&nowTm, &nowTmb.time);
    writeLen = _snprintf_s(prefixBuf,
                           prefixBufLen,
                           _TRUNCATE,
                           "[Time %04d%02d%02d %02d:%02d:%02d.%03d] [%5s] [tid %5lu] ",
                           nowTm.tm_year + 1900,
                           nowTm.tm_mon + 1,
                           nowTm.tm_mday,
                           nowTm.tm_hour,
                           nowTm.tm_min,
                           nowTm.tm_sec,
                           nowTmb.millitm,
                           sLogLevelStr[logLevel],
                           (unsigned long)GetCurrentThreadId());
#else
    struct timeval nowTmv;
    struct tm nowTm;

    if(prefixBuf == NULL || prefixLen == NULL || rollTime == NULL)
    {
        return ENT_LOG_BAD_ARGUMENT;
    }

    gettimeofday(&nowTmv, NULL);
    *rollTime = nowTmv.tv_sec;
    localtime_r(&nowTmv.tv_sec, &nowTm);
    writeLen = snprintf(prefixBuf,
                        prefixBufLen,
                        "[Time %04d%02d%02d %02d:%02d:%02d.%03ld] [%5s] [tid %5lu] ",
                        nowTm.tm_year + 1900,
                        nowTm.tm_mon + 1,
                        nowTm.tm_mday,
                        nowTm.tm_hour,
                        nowTm.tm_min,
                        nowTm.tm_sec,
                        (long)(nowTmv.tv_usec / 1000),
                        sLogLevelStr[logLevel],
                        (unsigned long int)pthread_self());
#endif

    if(writeLen < 0 || (size_t)writeLen >= prefixBufLen)
    {
        return ENT_LOG_FORMAT_FAILED;
    }

    *prefixLen = (size_t)writeLen;
    return ENT_SYS_NORMAL;
}

/* Test-only synchronization observations; never linked into ent. */
#ifdef ENT_LOG_FLUSH_TEST_HOOKS
extern void iENT_LogTestBeforeWait(int pendingFlushes);
extern void iENT_LogTestBeforeTimedFlush(void);
#else
#define iENT_LogTestBeforeWait(pendingFlushes) ((void)0)
#define iENT_LogTestBeforeTimedFlush() ((void)0)
#endif

/* The wait decision was made under cs, before taking ioCs. An option
 * update could have replaced that deadline in the meantime. Recheck in
 * the normal ioCs -> cs order, then release cs before FlushMaybe. */
static void iENT_LogFlushIfDue(ENT_LOG_CTX_INTERNAL* log)
{
    long long nowMs;
    bool due;
    MSG_ID_T flushSts = ENT_SYS_NORMAL;

    iENT_LogTestBeforeTimedFlush();
    iENT_LogIoLock(log);
#ifdef _WIN32
    EnterCriticalSection(&log->cs);
#else
    pthread_mutex_lock(&log->cs);
#endif
    nowMs = iENT_LogNowMs();
    due = !log->bufferThreadStop && log->flushIntervalMs > 0 &&
          log->pendingFlushes > 0 &&
          (log->lastFlushMs == 0 ||
           nowMs - log->lastFlushMs >= (long long)log->flushIntervalMs);
#ifdef _WIN32
    LeaveCriticalSection(&log->cs);
#else
    pthread_mutex_unlock(&log->cs);
#endif
    if(due)
    {
        FILE* fp = log->logFp == NULL ? stderr : log->logFp;
        flushSts = iENT_LogFlushMaybe(log, fp, true);
    }
    iENT_LogIoUnlock(log);

    if(flushSts < 0)
    {
#ifdef _WIN32
        EnterCriticalSection(&log->cs);
#else
        pthread_mutex_lock(&log->cs);
#endif
        if(log->bufferIoStatus >= 0)
        {
            log->bufferIoStatus = flushSts;
        }
#ifdef _WIN32
        LeaveCriticalSection(&log->cs);
#else
        pthread_mutex_unlock(&log->cs);
#endif
    }
}

#ifdef _WIN32
static DWORD WINAPI iENT_LogBufferThreadMain(LPVOID data)
#else
static void* iENT_LogBufferThreadMain(void* data)
#endif
{
    ENT_LOG_CTX_INTERNAL* log = (ENT_LOG_CTX_INTERNAL*)data;
    ENT_LOG_MSG_NODE* head = NULL;
    ENT_LOG_MSG_NODE* batchHead = NULL;
    ENT_LOG_MSG_NODE* batchTail = NULL;
    ENT_LOG_MSG_NODE* node = NULL;
    ENT_LOG_MSG_NODE* nextNode = NULL;
    int batchCount = 0;

    for(;;)
    {
        bool timedFlushDue = false;
#ifdef _WIN32
        EnterCriticalSection(&log->cs);
        while(log->bufferHead == NULL && !log->bufferThreadStop)
        {
            DWORD waitMs = INFINITE;
            if(log->flushIntervalMs > 0 && log->pendingFlushes > 0)
            {
                long long nowMs = iENT_LogNowMs();
                long long elapsedMs = nowMs - log->lastFlushMs;
                if(log->lastFlushMs == 0 || elapsedMs >= (long long)log->flushIntervalMs)
                {
                    timedFlushDue = true;
                    break;
                }
                waitMs = (DWORD)(log->flushIntervalMs - (int)elapsedMs);
                if(waitMs == 0)
                {
                    waitMs = 1;
                }
            }
            iENT_LogTestBeforeWait(log->pendingFlushes);
            SleepConditionVariableCS(&log->bufferCv, &log->cs, waitMs);
        }
        if(log->bufferHead == NULL && log->bufferThreadStop)
        {
            log->bufferThreadStarted = false;
            LeaveCriticalSection(&log->cs);
            break;
        }
        if(timedFlushDue)
        {
            LeaveCriticalSection(&log->cs);
            iENT_LogFlushIfDue(log);
            continue;
        }
#else
        pthread_mutex_lock(&log->cs);
        while(log->bufferHead == NULL && !log->bufferThreadStop)
        {
            if(log->flushIntervalMs > 0 && log->pendingFlushes > 0)
            {
                long long nowMs = iENT_LogNowMs();
                long long elapsedMs = nowMs - log->lastFlushMs;
                if(log->lastFlushMs == 0 || elapsedMs >= (long long)log->flushIntervalMs)
                {
                    timedFlushDue = true;
                    break;
                }
                else
                {
                    int waitMs = log->flushIntervalMs - (int)elapsedMs;
                    struct timespec ts;

                    if(waitMs <= 0)
                    {
                        waitMs = 1;
                    }
#ifdef __linux__
                    clock_gettime(CLOCK_MONOTONIC, &ts);
#else
                    clock_gettime(CLOCK_REALTIME, &ts);
#endif
                    ts.tv_sec += waitMs / 1000;
                    ts.tv_nsec += (long)(waitMs % 1000) * 1000000L;
                    if(ts.tv_nsec >= 1000000000L)
                    {
                        ts.tv_sec++;
                        ts.tv_nsec -= 1000000000L;
                    }
                    iENT_LogTestBeforeWait(log->pendingFlushes);
                    pthread_cond_timedwait(&log->bufferCv, &log->cs, &ts);
                    continue;
                }
            }
            iENT_LogTestBeforeWait(log->pendingFlushes);
            pthread_cond_wait(&log->bufferCv, &log->cs);
        }
        if(log->bufferHead == NULL && log->bufferThreadStop)
        {
            log->bufferThreadStarted = false;
            pthread_mutex_unlock(&log->cs);
            break;
        }
        if(timedFlushDue)
        {
            pthread_mutex_unlock(&log->cs);
            iENT_LogFlushIfDue(log);
            continue;
        }
#endif
        head = log->bufferHead;
        log->bufferHead = NULL;
        log->bufferTail = NULL;
#ifdef _WIN32
        LeaveCriticalSection(&log->cs);
#else
        pthread_mutex_unlock(&log->cs);
#endif

        while(head != NULL)
        {
            ENT_LOG_MSG_NODE* freeHead = NULL;
            MSG_ID_T batchIoStatus = ENT_SYS_NORMAL;
            batchHead = head;
            batchTail = NULL;
            batchCount = 0;
            while(head != NULL && batchCount < 64)
            {
                batchTail = head;
                head = head->next;
                batchCount++;
            }
            if(batchTail != NULL)
            {
                batchTail->next = NULL;
            }

            iENT_LogIoLock(log);
            for(node = batchHead; node != NULL; node = node->next)
            {
                MSG_ID_T rollSts = iENT_LogRollCheck(log, node->rollTime);
                if(rollSts < 0 && batchIoStatus >= 0)
                {
                    batchIoStatus = rollSts;
                }
                {
                    FILE* fp = log->logFp == NULL ? stderr : log->logFp;
                    if(fwrite(node->msg, 1, node->msgLen, fp) != node->msgLen && batchIoStatus >= 0)
                    {
                        batchIoStatus = ENT_LOG_IO_FAILED;
                    }
                    rollSts = iENT_LogFlushMaybe(log, fp, node->forceFlush || fp == stderr);
                    if(rollSts < 0 && batchIoStatus >= 0)
                    {
                        batchIoStatus = rollSts;
                    }
                }
            }
            iENT_LogIoUnlock(log);

#ifdef _WIN32
            EnterCriticalSection(&log->cs);
#else
            pthread_mutex_lock(&log->cs);
#endif
            if(batchIoStatus < 0 && log->bufferIoStatus >= 0)
            {
                log->bufferIoStatus = batchIoStatus;
            }

            node = batchHead;
            while(node != NULL)
            {
                nextNode = node->next;
                if(log->bufferQueuedBytes >= sizeof(*node) + node->msgCap)
                {
                    log->bufferQueuedBytes -= sizeof(*node) + node->msgCap;
                }
                else
                {
                    log->bufferQueuedBytes = 0;
                }
                if(node->pooled && log->poolFreeCount < 512)
                {
                    node->next = log->poolFreeHead;
                    log->poolFreeHead = node;
                    log->poolFreeCount++;
                }
                else
                {
                    node->next = freeHead;
                    freeHead = node;
                }
                node = nextNode;
            }
#ifdef _WIN32
            LeaveCriticalSection(&log->cs);
#else
            pthread_mutex_unlock(&log->cs);
#endif

            while(freeHead != NULL)
            {
                nextNode = freeHead->next;
                free(freeHead);
                freeHead = nextNode;
            }
        }
    }

#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

MSG_ID_T iENT_LogStartBufferThread(ENT_LOG_CTX_INTERNAL* log)
{
    MSG_ID_T sts = ENT_SYS_NORMAL;

#ifdef _WIN32
    EnterCriticalSection(&log->cs);
#else
    pthread_mutex_lock(&log->cs);
#endif
    if(log->bufferThreadStarted)
    {
#ifdef _WIN32
        LeaveCriticalSection(&log->cs);
#else
        pthread_mutex_unlock(&log->cs);
#endif
        return ENT_SYS_NORMAL;
    }
    log->bufferThreadStop = false;

#ifdef _WIN32
    log->bufferThread = CreateThread(NULL, 0, iENT_LogBufferThreadMain, log, 0, NULL);
    if(log->bufferThread == NULL)
    {
        sts = ENT_LOG_THREAD_FAILED;
    }
#else
    if(pthread_create(&log->bufferThread, NULL, iENT_LogBufferThreadMain, log) != 0)
    {
        sts = ENT_LOG_THREAD_FAILED;
    }
#endif

    if(sts == ENT_SYS_NORMAL)
    {
        log->bufferThreadStarted = true;
    }
    else
    {
        log->isBuffer = false;
        iENT_LogFastFlagSet(&log->isBufferFast, 0);
    }
#ifdef _WIN32
    LeaveCriticalSection(&log->cs);
#else
    pthread_mutex_unlock(&log->cs);
#endif

    return sts;
}

MSG_ID_T iENT_LogStopBufferThread(ENT_LOG_CTX_INTERNAL* log)
{
    bool shouldJoin = false;
    MSG_ID_T sts = ENT_SYS_NORMAL;

#ifdef _WIN32
    EnterCriticalSection(&log->cs);
#else
    pthread_mutex_lock(&log->cs);
#endif
    if(log->bufferThreadStarted)
    {
        log->bufferThreadStop = true;
        shouldJoin = true;
#ifdef _WIN32
        WakeAllConditionVariable(&log->bufferCv);
#else
        pthread_cond_broadcast(&log->bufferCv);
#endif
    }
#ifdef _WIN32
    LeaveCriticalSection(&log->cs);
#else
    pthread_mutex_unlock(&log->cs);
#endif

    if(!shouldJoin)
    {
        return ENT_SYS_NORMAL;
    }

#ifdef _WIN32
    if(WaitForSingleObject(log->bufferThread, INFINITE) == WAIT_FAILED)
    {
        sts = ENT_LOG_THREAD_FAILED;
    }
    else
    {
        CloseHandle(log->bufferThread);
        log->bufferThread = NULL;
    }
#else
    if(pthread_join(log->bufferThread, NULL) != 0)
    {
        sts = ENT_LOG_THREAD_FAILED;
    }
    else
    {
        memset(&log->bufferThread, 0, sizeof(log->bufferThread));
    }
#endif

    return sts;
}

MSG_ID_T iENT_LogQueueMessage(ENT_LOG_CTX_INTERNAL* log,
                              const char* msg,
                              size_t msgLen,
                              time_t rollTime,
                              bool forceFlush)
{
    ENT_LOG_MSG_NODE* node = NULL;
    bool usePool = false;
    size_t nodeCap = 0;
    size_t allocBytes = 0;

    if(log == NULL || msg == NULL || msgLen == 0)
    {
        return ENT_LOG_BAD_ARGUMENT;
    }

    if(!iENT_LogFastFlagGet(&log->isBufferFast))
    {
        return ENT_LOG_NON_FATAL;
    }

    usePool = msgLen <= 1024;
    nodeCap = usePool ? 1024 : msgLen;
    if(nodeCap > (size_t)-1 - sizeof(ENT_LOG_MSG_NODE))
    {
        return ENT_LOG_ALLOC_FAILED;
    }
    allocBytes = sizeof(ENT_LOG_MSG_NODE) + nodeCap;

#ifdef _WIN32
    EnterCriticalSection(&log->cs);
#else
    pthread_mutex_lock(&log->cs);
#endif
    if(!iENT_LogBufferReady(log))
    {
#ifdef _WIN32
        LeaveCriticalSection(&log->cs);
#else
        pthread_mutex_unlock(&log->cs);
#endif
        return ENT_LOG_NON_FATAL;
    }

    if(allocBytes > log->bufferQueueLimitBytes ||
       log->bufferQueuedBytes > log->bufferQueueLimitBytes - allocBytes)
    {
        if(log->bufferRejectedMessages != UINT64_MAX)
        {
            log->bufferRejectedMessages++;
        }
#ifdef _WIN32
        LeaveCriticalSection(&log->cs);
#else
        pthread_mutex_unlock(&log->cs);
#endif
        return ENT_LOG_QUEUE_FULL;
    }
    log->bufferQueuedBytes += allocBytes;

    if(usePool && log->poolFreeHead != NULL)
    {
        node = log->poolFreeHead;
        log->poolFreeHead = node->next;
        if(log->poolFreeCount > 0)
        {
            log->poolFreeCount--;
        }
    }

#ifdef _WIN32
    LeaveCriticalSection(&log->cs);
#else
    pthread_mutex_unlock(&log->cs);
#endif

    if(node == NULL)
    {
        if(usePool)
        {
            node = iENT_LogAllocNode(1024, true);
        }
        else
        {
            node = iENT_LogAllocNode(msgLen, false);
        }
        if(node == NULL)
        {
#ifdef _WIN32
            EnterCriticalSection(&log->cs);
#else
            pthread_mutex_lock(&log->cs);
#endif
            if(log->bufferQueuedBytes >= allocBytes)
            {
                log->bufferQueuedBytes -= allocBytes;
            }
            else
            {
                log->bufferQueuedBytes = 0;
            }
#ifdef _WIN32
            LeaveCriticalSection(&log->cs);
#else
            pthread_mutex_unlock(&log->cs);
#endif
            return ENT_LOG_ALLOC_FAILED;
        }
    }

    node->next = NULL;
    node->rollTime = rollTime;
    node->msgLen = msgLen;
    node->forceFlush = forceFlush;
    memcpy(node->msg, msg, msgLen);
    node->msg[msgLen] = '\0';

#ifdef _WIN32
    EnterCriticalSection(&log->cs);
#else
    pthread_mutex_lock(&log->cs);
#endif
    if(!iENT_LogBufferReady(log))
    {
        bool recycled = false;
        if(node->pooled && log->poolFreeCount < 512)
        {
            node->next = log->poolFreeHead;
            log->poolFreeHead = node;
            log->poolFreeCount++;
            recycled = true;
        }
        if(log->bufferQueuedBytes >= allocBytes)
        {
            log->bufferQueuedBytes -= allocBytes;
        }
        else
        {
            log->bufferQueuedBytes = 0;
        }
#ifdef _WIN32
        LeaveCriticalSection(&log->cs);
#else
        pthread_mutex_unlock(&log->cs);
#endif
        if(!recycled)
        {
            free(node);
        }
        return ENT_LOG_NON_FATAL;
    }

    if(log->bufferTail != NULL)
    {
        log->bufferTail->next = node;
    }
    else
    {
        log->bufferHead = node;
    }
    log->bufferTail = node;
#ifdef _WIN32
    WakeConditionVariable(&log->bufferCv);
    LeaveCriticalSection(&log->cs);
#else
    pthread_cond_signal(&log->bufferCv);
    pthread_mutex_unlock(&log->cs);
#endif

    return ENT_SYS_NORMAL;
}

MSG_ID_T iENT_LogVRaw(ENT_LOG_CTX_INTERNAL* log, const char* format, va_list va_args)
{
    char stackBuf[512];
    char* msgBuf = stackBuf;
    size_t msgLen = 0;
    MSG_ID_T sts = ENT_SYS_NORMAL;
    bool useBuffer = false;
    MSG_ID_T queueSts = ENT_SYS_NORMAL;

    sts = iENT_LogFormatMessage(format, va_args, stackBuf, sizeof(stackBuf), &msgBuf, &msgLen);
    if(sts < 0)
    {
        return sts;
    }

    useBuffer = iENT_LogFastFlagGet(&log->isBufferFast) ? true : false;

    if(useBuffer)
    {
        queueSts = iENT_LogQueueMessage(log, msgBuf, msgLen, time(NULL), false);
        if(queueSts == ENT_SYS_NORMAL)
        {
            if(msgBuf != stackBuf)
            {
                free(msgBuf);
            }
            return ENT_SYS_NORMAL;
        }
        if(queueSts == ENT_LOG_QUEUE_FULL)
        {
            if(msgBuf != stackBuf)
            {
                free(msgBuf);
            }
            return queueSts;
        }
    }

    iENT_LogIoLock(log);

    time_t nowTime = time(NULL);
    {
        /* A failed rollover must not drop the message: keep writing to the
         * current stream and report the failure, matching the buffered path. */
        MSG_ID_T rollSts = iENT_LogRollCheck(log, nowTime);
        if(rollSts < 0)
        {
            sts = rollSts;
        }
    }

    FILE* fp = log->logFp == NULL ? stderr : log->logFp;

    if(fwrite(msgBuf, 1, msgLen, fp) != msgLen)
    {
        if(sts >= 0)
        {
            sts = ENT_LOG_IO_FAILED;
        }
        goto END_OF_ROUTINE;
    }
    {
        MSG_ID_T flushSts = iENT_LogFlushMaybe(log, fp, fp == stderr);
        if(flushSts < 0 && sts >= 0)
        {
            sts = flushSts;
        }
    }
    if(sts < 0)
    {
        goto END_OF_ROUTINE;
    }
    iENT_LogIoUnlock(log);

END_OF_ROUTINE:
    if(sts < 0)
    {
        iENT_LogIoUnlock(log);
    }

    if(msgBuf != stackBuf)
    {
        free(msgBuf);
    }

    return sts < 0 ? sts : ENT_SYS_NORMAL;
}

MSG_ID_T iENT_LogVPrint(ENT_LOG_CTX_INTERNAL* log, ENT_LOG_LEV_E logLevel, const char* format, va_list va_args)
{
    char prefixBuf[96];
    char stackBuf[512];
    char* msgBuf = stackBuf;
    size_t msgLen = 0;
    size_t prefixLen = 0;
    char lineStackBuf[1024];
    char* lineBuf = lineStackBuf;
    size_t lineLen = 0;
    time_t rollTime = 0;
    MSG_ID_T sts = ENT_SYS_NORMAL;
    bool debugMirror = false;
    bool useBuffer = false;
    MSG_ID_T queueSts = ENT_SYS_NORMAL;

    if(iENT_LogFormatMessage(format, va_args, stackBuf, sizeof(stackBuf), &msgBuf, &msgLen) < 0)
    {
        return ENT_LOG_FORMAT_FAILED;
    }

    if(iENT_LogFormatPrefix(logLevel, prefixBuf, sizeof(prefixBuf), &prefixLen, &rollTime) < 0)
    {
        if(msgBuf != stackBuf)
        {
            free(msgBuf);
        }
        return ENT_LOG_FORMAT_FAILED;
    }

    lineLen = prefixLen + msgLen;
    if(lineLen + 1 > sizeof(lineStackBuf))
    {
        lineBuf = (char*)malloc(lineLen + 1);
        if(lineBuf == NULL)
        {
            if(msgBuf != stackBuf)
            {
                free(msgBuf);
            }
            return ENT_LOG_ALLOC_FAILED;
        }
    }
    memcpy(lineBuf, prefixBuf, prefixLen);
    memcpy(lineBuf + prefixLen, msgBuf, msgLen);
    lineBuf[lineLen] = '\0';

    debugMirror = iENT_LogFastFlagGet(&log->isDebugFast) ? true : false;
    if(debugMirror)
    {
        fwrite(lineBuf, 1, lineLen, stdout);
    }

    useBuffer = iENT_LogFastFlagGet(&log->isBufferFast) ? true : false;
    if(useBuffer)
    {
        queueSts = iENT_LogQueueMessage(log, lineBuf, lineLen, rollTime, logLevel <= LOG_LEV_ERROR_E);
        if(queueSts == ENT_SYS_NORMAL)
        {
            if(lineBuf != lineStackBuf)
            {
                free(lineBuf);
            }
            if(msgBuf != stackBuf)
            {
                free(msgBuf);
            }
            return ENT_SYS_NORMAL;
        }
        if(queueSts == ENT_LOG_QUEUE_FULL)
        {
            if(lineBuf != lineStackBuf)
            {
                free(lineBuf);
            }
            if(msgBuf != stackBuf)
            {
                free(msgBuf);
            }
            return queueSts;
        }
    }

    iENT_LogIoLock(log);

    {
        /* Same fallback contract as iENT_LogVRaw: a failed rollover is
         * reported, but the record still reaches the current stream. */
        MSG_ID_T rollSts = iENT_LogRollCheck(log, rollTime);
        if(rollSts < 0)
        {
            sts = rollSts;
        }
    }
    FILE* fp = log->logFp == NULL ? stderr : log->logFp;

    if(fwrite(lineBuf, 1, lineLen, fp) != lineLen)
    {
        if(sts >= 0)
        {
            sts = ENT_LOG_IO_FAILED;
        }
        goto END_OF_ROUTINE;
    }
    {
        MSG_ID_T flushSts = iENT_LogFlushMaybe(log, fp, fp == stderr || logLevel <= LOG_LEV_ERROR_E);
        if(flushSts < 0 && sts >= 0)
        {
            sts = flushSts;
        }
    }
    if(sts < 0)
    {
        goto END_OF_ROUTINE;
    }
    iENT_LogIoUnlock(log);

END_OF_ROUTINE:
    if(sts < 0)
    {
        iENT_LogIoUnlock(log);
    }

    if(lineBuf != lineStackBuf)
    {
        free(lineBuf);
    }
    if(msgBuf != stackBuf)
    {
        free(msgBuf);
    }

    return sts < 0 ? sts : ENT_SYS_NORMAL;
}

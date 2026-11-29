#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#endif

#include "ient_comm.h"
#include "ient_runtime.h"
#include "ent_msg.h"
#include "ent_utility.h"

ENT_CTX gEntCtx;

typedef struct
{
    UTL_LOCK lock;
    UTL_CV cv;
    volatile int ready;
    volatile MSG_ID_T wait_status;
} CV_WAKE_PROBE;

static int expect_true(int condition, const char* message)
{
    if(!condition)
    {
        fprintf(stderr, "%s\n", message);
        return 1;
    }
    return 0;
}

static void sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

MSG_ID_T ENT_LogInit(void){return 0;}
MSG_ID_T ENT_LogClose(void){return 0;}
MSG_ID_T ENT_LogInitHandle(ENT_LOG* pLogHandle, const char* moduleName, const char* logPath){(void)pLogHandle;(void)moduleName;(void)logPath;return 0;}
MSG_ID_T ENT_LogSetOption(ENT_LOG logHandle, ENT_LOG_OPTIONS_E option, const void* arg){(void)logHandle;(void)option;(void)arg;return 0;}
MSG_ID_T ENT_LogCloseHandle(ENT_LOG logHandle){(void)logHandle;return 0;}
MSG_ID_T ENT_LogRaw(ENT_LOG logHandle, const char* format, ...){(void)logHandle;(void)format;return 0;}
MSG_ID_T ENT_LogFatal(ENT_LOG logHandle, const char* format, ...){(void)logHandle;(void)format;return 0;}
MSG_ID_T ENT_LogError(ENT_LOG logHandle, const char* format, ...){(void)logHandle;(void)format;return 0;}
MSG_ID_T ENT_LogWarn(ENT_LOG logHandle, const char* format, ...){(void)logHandle;(void)format;return 0;}
MSG_ID_T ENT_LogPrint(ENT_LOG logHandle, const char* format, ...){(void)logHandle;(void)format;return 0;}
MSG_ID_T ENT_LogDebug(ENT_LOG logHandle, const char* format, ...){(void)logHandle;(void)format;return 0;}

#ifdef _WIN32
static DWORD WINAPI cv_wait_thread(LPVOID data)
#else
static void* cv_wait_thread(void* data)
#endif
{
    CV_WAKE_PROBE* probe = (CV_WAKE_PROBE*)data;
    probe->wait_status = UTL_LockEnter(probe->lock);
    if(probe->wait_status != ENT_SYS_NORMAL)
    {
#ifdef _WIN32
        return 0;
#else
        return NULL;
#endif
    }
    while(!probe->ready)
    {
        probe->wait_status = UTL_CVWaitForever(probe->cv, probe->lock, RW_WRITE_E);
        if(probe->wait_status != ENT_SYS_NORMAL)
        {
            UTL_LockLeave(probe->lock);
#ifdef _WIN32
            return 0;
#else
            return NULL;
#endif
        }
    }
    probe->wait_status = UTL_LockLeave(probe->lock);
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static int test_rw_lock_requires_explicit_mode(void)
{
    UTL_LOCK lock = NULL;
    if(expect_true(UTL_LockInitEx(&lock, "rw", LOCK_RW_E) == ENT_SYS_NORMAL,
                   "UTL_LockInitEx should create an rw lock") != 0)
    {
        return 1;
    }
    if(expect_true(UTL_LockEnter(lock) == ENT_UTHD_RWMODE_REQUIRED,
                   "UTL_LockEnter should reject rw locks without explicit mode") != 0)
    {
        UTL_LockClose(&lock);
        return 1;
    }
    if(expect_true(UTL_LockLeave(lock) == ENT_UTHD_RWMODE_REQUIRED,
                   "UTL_LockLeave should reject rw locks without explicit mode") != 0)
    {
        UTL_LockClose(&lock);
        return 1;
    }
    return expect_true(UTL_LockClose(&lock) == ENT_SYS_NORMAL,
                       "UTL_LockClose should release the rw lock");
}

static int test_cv_wait_rejects_spin_lock(void)
{
    UTL_LOCK lock = NULL;
    UTL_CV cv = NULL;
    if(expect_true(UTL_LockInitEx(&lock, "spin", LOCK_SPIN_E) == ENT_SYS_NORMAL,
                   "UTL_LockInitEx should create a spin lock") != 0)
    {
        return 1;
    }
    if(expect_true(UTL_CVInit(&cv, "cv") == ENT_SYS_NORMAL,
                   "UTL_CVInit should create a condition variable") != 0)
    {
        UTL_LockClose(&lock);
        return 1;
    }
    if(expect_true(UTL_CVWait(cv, lock, 1, RW_WRITE_E) == ENT_UTHD_UNSUPPORTED_LOCK,
                   "UTL_CVWait should reject spin locks") != 0)
    {
        UTL_CVClose(&cv);
        UTL_LockClose(&lock);
        return 1;
    }
    UTL_CVClose(&cv);
    return expect_true(UTL_LockClose(&lock) == ENT_SYS_NORMAL,
                       "UTL_LockClose should release the spin lock");
}

static int test_cv_wait_timeout_semantics(void)
{
    UTL_LOCK lock = NULL;
    UTL_CV cv = NULL;
    MSG_ID_T wait_sts = ENT_SYS_NORMAL;
    if(expect_true(UTL_LockInit(&lock, "mutex") == ENT_SYS_NORMAL,
                   "UTL_LockInit should create a mutex for timeout test") != 0)
    {
        return 1;
    }
    if(expect_true(UTL_CVInit(&cv, "cv") == ENT_SYS_NORMAL,
                   "UTL_CVInit should create a cv for timeout test") != 0)
    {
        UTL_LockClose(&lock);
        return 1;
    }
    if(expect_true(UTL_LockEnter(lock) == ENT_SYS_NORMAL,
                   "UTL_LockEnter should acquire mutex before timed wait") != 0)
    {
        UTL_CVClose(&cv);
        UTL_LockClose(&lock);
        return 1;
    }
    wait_sts = UTL_CVWait(cv, lock, 20, RW_WRITE_E);
    if(expect_true(wait_sts == ENT_UTHD_WAIT_TIMEOUT,
                   "UTL_CVWait should return timeout semantics") != 0)
    {
        UTL_LockLeave(lock);
        UTL_CVClose(&cv);
        UTL_LockClose(&lock);
        return 1;
    }
    UTL_LockLeave(lock);
    UTL_CVClose(&cv);
    return expect_true(UTL_LockClose(&lock) == ENT_SYS_NORMAL,
                       "UTL_LockClose should release the mutex after timeout test");
}

static int test_cv_explicit_wait_contract(void)
{
    UTL_LOCK lock = NULL;
    UTL_CV cv = NULL;
    MSG_ID_T sts = ENT_SYS_NORMAL;
    int failures = 0;

    if(expect_true(UTL_LockInit(&lock, "finite-wait-lock") == ENT_SYS_NORMAL,
                   "finite wait needs a mutex") != 0)
        return 1;
    if(expect_true(UTL_CVInit(&cv, "finite-wait-cv") == ENT_SYS_NORMAL,
                   "finite wait needs a condition variable") != 0)
    {
        UTL_LockClose(&lock);
        return 1;
    }
    if(expect_true(UTL_LockEnter(lock) == ENT_SYS_NORMAL,
                   "finite wait requires the caller to hold the lock") != 0)
    {
        UTL_CVClose(&cv);
        UTL_LockClose(&lock);
        return 1;
    }

    sts = UTL_CVWaitFor(cv, lock, 0, RW_WRITE_E);
    failures += expect_true(sts == ENT_UTHD_WAIT_TIMEOUT,
                            "explicit 0ms must immediately time out, not wait forever");
    sts = UTL_CVWaitFor(cv, lock, 15, RW_WRITE_E);
    failures += expect_true(sts == ENT_UTHD_WAIT_TIMEOUT,
                            "explicit positive duration must time out if not notified");
    sts = UTL_CVWaitFor(cv, lock, -1, RW_WRITE_E);
    failures += expect_true(sts == ENT_UTHD_INVALID_ARGUMENT,
                            "explicit finite API must reject negative duration");
    failures += expect_true(UTL_LockLeave(lock) == ENT_SYS_NORMAL,
                            "timed CV wait must return with the mutex held");
    failures += expect_true(UTL_CVClose(&cv) == ENT_SYS_NORMAL,
                            "finite-wait CV close must succeed");
    failures += expect_true(UTL_LockClose(&lock) == ENT_SYS_NORMAL,
                            "finite-wait mutex close must succeed");
    return failures;
}

static int test_cv_wait_and_wake_roundtrip(void)
{
    UTL_LOCK lock = NULL;
    UTL_CV cv = NULL;
    CV_WAKE_PROBE probe;
    memset(&probe, 0, sizeof(probe));
    probe.wait_status = -999;
    if(expect_true(UTL_LockInit(&lock, "mutex") == ENT_SYS_NORMAL,
                   "UTL_LockInit should create a mutex for wake test") != 0)
    {
        return 1;
    }
    if(expect_true(UTL_CVInit(&cv, "cv") == ENT_SYS_NORMAL,
                   "UTL_CVInit should create a cv for wake test") != 0)
    {
        UTL_LockClose(&lock);
        return 1;
    }
    probe.lock = lock;
    probe.cv = cv;
#ifdef _WIN32
    {
        HANDLE th = CreateThread(NULL, 0, cv_wait_thread, &probe, 0, NULL);
        if(expect_true(th != NULL, "cv wait helper thread should start on Windows") != 0)
        {
            UTL_CVClose(&cv);
            UTL_LockClose(&lock);
            return 1;
        }
        sleep_ms(20);
        UTL_LockEnter(lock);
        probe.ready = 1;
        UTL_CVWake(cv);
        UTL_LockLeave(lock);
        WaitForSingleObject(th, INFINITE);
        CloseHandle(th);
    }
#else
    {
        pthread_t th;
        if(expect_true(pthread_create(&th, NULL, cv_wait_thread, &probe) == 0,
                       "cv wait helper thread should start on POSIX") != 0)
        {
            UTL_CVClose(&cv);
            UTL_LockClose(&lock);
            return 1;
        }
        sleep_ms(20);
        UTL_LockEnter(lock);
        probe.ready = 1;
        UTL_CVWake(cv);
        UTL_LockLeave(lock);
        pthread_join(th, NULL);
    }
#endif
    if(expect_true(probe.wait_status == ENT_SYS_NORMAL,
                   "helper thread should complete cv wait/wake roundtrip") != 0)
    {
        UTL_CVClose(&cv);
        UTL_LockClose(&lock);
        return 1;
    }
    UTL_CVClose(&cv);
    return expect_true(UTL_LockClose(&lock) == ENT_SYS_NORMAL,
                       "UTL_LockClose should release the mutex after wake test");
}

static int test_name_lifecycle(const char* value)
{
    const UTL_LOCK_TYPE_T types[] = {LOCK_MUTEX_E, LOCK_RW_E, LOCK_SPIN_E};
    const UTL_LOCK_RW_TYPE_T modes[] = {RW_WRITE_E, RW_READ_E};
    UTL_LOCK locks[3] = {NULL, NULL, NULL};
    UTL_CV cv = NULL;
    char* name = NULL;
    int failures = 0;
    size_t i;

    if(value != NULL)
    {
        size_t len = strlen(value) + 1;
        name = (char*)malloc(len);
        if(expect_true(name != NULL, "caller name allocation should succeed") != 0)
        {
            return 1;
        }
        memcpy(name, value, len);
    }

    for(i = 0; i < sizeof(types) / sizeof(types[0]); i++)
    {
        failures += expect_true(UTL_LockInitEx(&locks[i], name, types[i]) == ENT_SYS_NORMAL &&
                                locks[i] != NULL,
                                "lock init should succeed for name lifecycle test");
    }
    failures += expect_true(UTL_CVInit(&cv, name) == ENT_SYS_NORMAL && cv != NULL,
                            "CV init should succeed for name lifecycle test");

    /* The caller may release its name as soon as initialization finishes. */
    free(name);
    int ready = failures == 0;
    if(cv != NULL)
    {
        if(ready)
        {
            failures += expect_true(UTL_CVWake(cv) == ENT_SYS_NORMAL &&
                                    UTL_CVWakeAll(cv) == ENT_SYS_NORMAL,
                                    "CV should support notification after name release");
        }
        failures += expect_true(UTL_CVClose(&cv) == ENT_SYS_NORMAL && cv == NULL,
                                "CV close should succeed and clear the handle");
    }

    for(i = 0; i < sizeof(types) / sizeof(types[0]); i++)
    {
        int released = 1;
        if(locks[i] == NULL)
        {
            continue;
        }
        if(ready)
        {
            size_t j;
            size_t count = types[i] == LOCK_RW_E ? 2 : 1;
            for(j = 0; j < count; j++)
            {
                if(expect_true(UTL_LockEnterEx(locks[i], modes[j]) == ENT_SYS_NORMAL,
                               "lock should be usable after name release") != 0)
                {
                    failures++;
                    break;
                }
                released = UTL_LockLeaveEx(locks[i], modes[j]) == ENT_SYS_NORMAL;
                failures += expect_true(released, "lock release should succeed after name release");
                if(!released)
                {
                    break;
                }
            }
        }
        /* Do not destroy a lock if its release failed. */
        if(released)
        {
            failures += expect_true(UTL_LockClose(&locks[i]) == ENT_SYS_NORMAL && locks[i] == NULL,
                                    "lock close should succeed and clear the handle");
        }
    }
    return failures;
}

int main(void)
{
    int failures = 0;
    failures += test_rw_lock_requires_explicit_mode();
    failures += test_cv_wait_rejects_spin_lock();
    failures += test_cv_wait_timeout_semantics();
    failures += test_cv_explicit_wait_contract();
    failures += test_cv_wait_and_wake_roundtrip();
    failures += test_name_lifecycle("caller-name");
    failures += test_name_lifecycle("");
    failures += test_name_lifecycle(NULL);
    if(failures != 0)
    {
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

/*-----------------------------------------------------------------------------
 *   Copyright 2019 Fei Li
 * 
 *   Licensed under the Apache License, Version 2.0 (the "License");
 *   you may not use this file except in compliance with the License.
 *   You may obtain a copy of the License at
 * 
 *     http://www.apache.org/licenses/LICENSE-2.0
 * 
 *   Unless required by applicable law or agreed to in writing, software
 *   distributed under the License is distributed on an "AS IS" BASIS,
 *   WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *   See the License for the specific language governing permissions and
 *   limitations under the License.
 *
 *-----------------------------------------------------------------------------
 */
#ifdef _WIN32
#include "windows.h"
#else
#include <pthread.h>
#include <time.h>
#endif
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "ent_log.h"
#include "ent_msg.h"
#include "ent_thread.h"
#include "ent_utility.h"
#include "ient_comm.h"

typedef struct THREAD_DB
{
    DLL_D_HDR      dllLnk;
#ifdef _WIN32
    HANDLE         thHandle;
    DWORD          thId;
    PTHREAD_START_ROUTINE thProc;
    void*          thData;
    UTL_LOCK       startLock;
    UTL_CV         startCv;
    int            startState;
    bool           startFailed;
#else
    void*          thHandle;
    pthread_t      thId;
    PTHREAD_START_ROUTINE thProc;
    void*          thData;
    UTL_LOCK        doneLock;
    UTL_CV          doneCv;
    bool            finished;
    int             startState;
    bool            startFailed;
#endif
    unsigned int    tag;
}THREAD_DB;

enum
{
    ENT_THREAD_START_PENDING_E = 0,
    ENT_THREAD_START_RUN_E,
    ENT_THREAD_START_ABORT_E
};

#ifdef ENT_THREAD_TEST_HOOKS
static void (*sThreadTestBeforeStartHook)(void) = NULL;
static void (*sThreadTestCloseJoinHook)(void) = NULL;
static void (*sThreadTestReapHook)(bool, uintptr_t, bool) = NULL;

void iENT_ThreadTestSetBeforeStartHook(void (*hook)(void))
{
    sThreadTestBeforeStartHook = hook;
}

void iENT_ThreadTestSetCloseJoinHook(void (*hook)(void))
{
    sThreadTestCloseJoinHook = hook;
}

/* Owner-side observation in the direct-source test target only.
 * reaped=false carries the real native exit value; reaped=true is after free. */
void iENT_ThreadTestSetReapHook(void (*hook)(bool, uintptr_t, bool))
{
    sThreadTestReapHook = hook;
}

static void iENT_ThreadTestBeforeStart(void)
{
    if(sThreadTestBeforeStartHook != NULL)
    {
        sThreadTestBeforeStartHook();
    }
}

static void iENT_ThreadTestCloseJoin(void)
{
    if(sThreadTestCloseJoinHook != NULL)
    {
        sThreadTestCloseJoinHook();
    }
}
#ifdef _WIN32
static void iENT_ThreadTestJoined(HANDLE handle)
{
    if(sThreadTestReapHook != NULL)
    {
        DWORD result = 0;
        BOOL known = GetExitCodeThread(handle, &result);
        sThreadTestReapHook(false, (uintptr_t)result, known != 0);
    }
}
#else
static void iENT_ThreadTestJoined(void* result)
{
    if(sThreadTestReapHook != NULL)
    {
        sThreadTestReapHook(false, (uintptr_t)result, true);
    }
}
#endif

static void iENT_ThreadTestReaped(void)
{
    if(sThreadTestReapHook != NULL)
    {
        sThreadTestReapHook(true, 0, false);
    }
}
#else
#define iENT_ThreadTestBeforeStart() ((void)0)
#define iENT_ThreadTestCloseJoin() ((void)0)
#define iENT_ThreadTestJoined(result) ((void)0)
#define iENT_ThreadTestReaped() ((void)0)
#endif

#ifdef _WIN32
static DWORD WINAPI iENT_ThreadProc(void* data)
{
    THREAD_DB* thDb = (THREAD_DB*)data;
    MSG_ID_T waitSts;
    int state;

    iENT_ThreadTestBeforeStart();
    UTL_LockEnter(thDb->startLock);
    while(thDb->startState == ENT_THREAD_START_PENDING_E)
    {
        waitSts = UTL_CVWaitForever(thDb->startCv, thDb->startLock, RW_WRITE_E);
        if(waitSts < 0)
        {
            thDb->startState = ENT_THREAD_START_ABORT_E;
            thDb->startFailed = true;
            break;
        }
    }
    state = thDb->startState;
    UTL_LockLeave(thDb->startLock);
    if(state != ENT_THREAD_START_RUN_E)
    {
        return 0;
    }
    return thDb->thProc(thDb->thData);
}
#endif

#define ENT_TH_TAG (0xEB90CA8F)

typedef enum ENT_TH_STATE_E
{
    ENT_TH_STATE_ACTIVE_E = 0,
    ENT_TH_STATE_CLOSING_E,
    ENT_TH_STATE_CLOSED_E
} ENT_TH_STATE_E;

typedef struct ENT_TH_CTX
{
    unsigned int    tag;
    UTL_LOCK        dllLock;
    UTL_CV          lifecycleCV;
    DLL_D_HDR       dllHeader;
    ENT_TH_STATE_E  state;
    unsigned int    activeCalls;
}ENT_TH_CTX;

static MSG_ID_T iENT_ThreadBeginCall(ENT_THREAD handle, ENT_TH_CTX** outCtx)
{
    ENT_TH_CTX* thCtx = (ENT_TH_CTX*)handle;

    if(outCtx == NULL || handle == NULL)
    {
        return ENT_THRD_INVALID_ARGUMENT;
    }
    *outCtx = NULL;
    if(thCtx->tag != ENT_TH_TAG)
    {
        return ENT_THRD_INVALID_HANDLE;
    }
    if(UTL_LockEnter(thCtx->dllLock) < 0)
    {
        return ENT_THRD_LOCK_FAILED;
    }
    if(thCtx->tag != ENT_TH_TAG || thCtx->state != ENT_TH_STATE_ACTIVE_E)
    {
        UTL_LockLeave(thCtx->dllLock);
        return ENT_THRD_INVALID_HANDLE;
    }
    thCtx->activeCalls++;
    UTL_LockLeave(thCtx->dllLock);
    *outCtx = thCtx;
    return ENT_SYS_NORMAL;
}

static void iENT_ThreadEndCall(ENT_TH_CTX* thCtx)
{
    if(thCtx == NULL || UTL_LockEnter(thCtx->dllLock) < 0)
    {
        return;
    }
    if(thCtx->activeCalls > 0)
    {
        thCtx->activeCalls--;
    }
    if(thCtx->state == ENT_TH_STATE_CLOSING_E && thCtx->activeCalls == 0)
    {
        UTL_CVWakeAll(thCtx->lifecycleCV);
    }
    UTL_LockLeave(thCtx->dllLock);
}

static MSG_ID_T iENT_ThreadRecordDestroySync(THREAD_DB* thDb)
{
    MSG_ID_T sts;

    if(thDb == NULL)
    {
        return ENT_THRD_INVALID_ARGUMENT;
    }
#ifdef _WIN32
    if(thDb->startCv != NULL)
    {
        sts = UTL_CVClose(&thDb->startCv);
        if(sts < 0)
        {
            IENT_LOG_WARN("UTL_CVClose failed for thread start cv, sts [%d].\n", sts);
            return ENT_THRD_LOCK_FAILED;
        }
    }
    if(thDb->startLock != NULL)
    {
        sts = UTL_LockClose(&thDb->startLock);
        if(sts < 0)
        {
            IENT_LOG_WARN("UTL_LockClose failed for thread start lock, sts [%d].\n", sts);
            return ENT_THRD_LOCK_FAILED;
        }
    }
#else
    if(thDb->doneCv != NULL)
    {
        sts = UTL_CVClose(&thDb->doneCv);
        if(sts < 0)
        {
            IENT_LOG_WARN("UTL_CVClose failed for thread done cv, sts [%d].\n", sts);
            return ENT_THRD_LOCK_FAILED;
        }
    }
    if(thDb->doneLock != NULL)
    {
        sts = UTL_LockClose(&thDb->doneLock);
        if(sts < 0)
        {
            IENT_LOG_WARN("UTL_LockClose failed for thread done lock, sts [%d].\n", sts);
            return ENT_THRD_LOCK_FAILED;
        }
    }
#endif
    return ENT_SYS_NORMAL;
}

static MSG_ID_T iENT_ThreadContextDestroySync(ENT_TH_CTX* thCtx)
{
    MSG_ID_T sts;

    if(thCtx == NULL)
    {
        return ENT_THRD_INVALID_ARGUMENT;
    }
    if(thCtx->lifecycleCV != NULL)
    {
        sts = UTL_CVClose(&thCtx->lifecycleCV);
        if(sts < 0)
        {
            IENT_LOG_WARN("UTL_CVClose failed for thread lifecycle cv, sts [%d].\n", sts);
            return ENT_THRD_LOCK_FAILED;
        }
    }
    if(thCtx->dllLock != NULL)
    {
        sts = UTL_LockClose(&thCtx->dllLock);
        if(sts < 0)
        {
            IENT_LOG_WARN("UTL_LockClose failed for thread lifecycle lock, sts [%d].\n", sts);
            return ENT_THRD_LOCK_FAILED;
        }
    }
    return ENT_SYS_NORMAL;
}

static bool iENT_ThreadHasCurrentThread(ENT_TH_CTX* thCtx)
{
    DLL_D_HDR* current;

    if(thCtx == NULL)
    {
        return false;
    }

    current = thCtx->dllHeader.fw_ptr;
    while(current != &thCtx->dllHeader)
    {
        THREAD_DB* thDb = (THREAD_DB*)current;
#ifdef _WIN32
        if(thDb->thId == GetCurrentThreadId())
#else
        if(pthread_equal(thDb->thId, pthread_self()) != 0)
#endif
        {
            return true;
        }
        current = current->fw_ptr;
    }

    return false;
}

#ifndef _WIN32
static clockid_t iENT_ThreadCondClockId(void)
{
#if defined(__linux__)
    return CLOCK_MONOTONIC;
#else
    return CLOCK_REALTIME;
#endif
}

static int64_t iENT_ThreadNowMs(void)
{
    struct timespec now;
    clock_gettime(iENT_ThreadCondClockId(), &now);
    /* Round up: a positive timeout must not expire early because the
     * millisecond representation truncated the current fraction. */
    return (int64_t)now.tv_sec * 1000 + (now.tv_nsec + 999999) / 1000000;
}

/* Publish callback completion for both native normal exit paths. The
 * owner still performs pthread_join before destroying the record. */
static void iENT_ThreadFinished(void* data)
{
    THREAD_DB* thDb = (THREAD_DB*)data;

    UTL_LockEnter(thDb->doneLock);
    thDb->finished = true;
    UTL_CVWakeAll(thDb->doneCv);
    UTL_LockLeave(thDb->doneLock);
}

static void* iENT_ThreadProc(void* data)
{
    THREAD_DB* thDb = (THREAD_DB*)data;
    void* retVal = NULL;
    MSG_ID_T waitSts;
    if(thDb == NULL || thDb->thProc == NULL)
    {
        return NULL;
    }

    iENT_ThreadTestBeforeStart();
    UTL_LockEnter(thDb->doneLock);
    while(thDb->startState == ENT_THREAD_START_PENDING_E)
    {
        waitSts = UTL_CVWaitForever(thDb->doneCv, thDb->doneLock, RW_WRITE_E);
        if(waitSts < 0)
        {
            thDb->startState = ENT_THREAD_START_ABORT_E;
            thDb->startFailed = true;
            break;
        }
    }
    if(thDb->startState == ENT_THREAD_START_ABORT_E)
    {
        thDb->finished = true;
        UTL_CVWakeAll(thDb->doneCv);
        UTL_LockLeave(thDb->doneLock);
        return NULL;
    }
    UTL_LockLeave(thDb->doneLock);

    pthread_cleanup_push(iENT_ThreadFinished, thDb);
    retVal = thDb->thProc(thDb->thData);
    pthread_cleanup_pop(1);
    return retVal;
}
#endif

ENT_PUBLIC MSG_ID_T ENT_ThreadInit(ENT_THREAD* pthHandle)
{   
    MSG_ID_T     sts=0;
    ENT_TH_CTX*  thCtx=NULL;
    if(pthHandle==NULL)
    {
        IENT_LOG_ERROR("thread init handle is null\n");
        return ENT_THRD_INVALID_ARGUMENT;
    }
    thCtx = (ENT_TH_CTX*)malloc(sizeof(ENT_TH_CTX));
    if(thCtx == NULL)
    {
        IENT_LOG_ERROR("malloc failed\n");
        return ENT_THRD_ALLOC_FAILED;
    }
    memset(thCtx,0,sizeof(ENT_TH_CTX));
    thCtx->tag = ENT_TH_TAG;
    sts = UTL_LockInit(&thCtx->dllLock,"ENT_ThreadInit");
    if(sts<0)
    {
        IENT_LOG_ERROR("UTL_LockInit failed,sts [%d].\n",sts);
        free(thCtx);
        return ENT_THRD_LOCK_FAILED;
    }
    sts = UTL_CVInit(&thCtx->lifecycleCV,"ENT_ThreadInit");
    if(sts<0)
    {
        IENT_LOG_ERROR("UTL_CVInit failed,sts [%d].\n",sts);
        UTL_LockClose(&thCtx->dllLock);
        free(thCtx);
        return ENT_THRD_LOCK_FAILED;
    }
    UTL_DllInitHead(&thCtx->dllHeader);
    thCtx->state = ENT_TH_STATE_ACTIVE_E;
    thCtx->activeCalls = 0;
    *pthHandle = thCtx;
    return ENT_SYS_NORMAL;
}
#ifdef _WIN32
ENT_PUBLIC MSG_ID_T ENT_ThreadDetachCreate(ENT_THREAD handle,PTHREAD_START_ROUTINE thProc,void* thData)
{
    MSG_ID_T     sts=0;
    ENT_TH_CTX*  thCtx=NULL;
    HANDLE       tmpHandle;
    DWORD        thId;

    if(thProc==NULL)
    {
        IENT_LOG_ERROR("thread handle is null\n");
        return ENT_THRD_INVALID_ARGUMENT;
    }
    sts = iENT_ThreadBeginCall(handle, &thCtx);
    if(sts < 0)
    {
        IENT_LOG_ERROR("break handle\n");
        return sts;
    }

    tmpHandle = CreateThread(NULL,0,thProc,thData,0,&thId);
     if(tmpHandle == NULL)
     {
         IENT_LOG_ERROR("CreateThread failed,error code %u\n",GetLastError());
         iENT_ThreadEndCall(thCtx);
         return ENT_THRD_CREATE_FAILED;
     }

     CloseHandle(tmpHandle);
     IENT_LOG_PRINT("CreateThread sucessful,thread id is %d\n",thId);
    iENT_ThreadEndCall(thCtx);
    return ENT_SYS_NORMAL;
}

ENT_PUBLIC MSG_ID_T ENT_ThreadCreate(ENT_THREAD_ID* tid,ENT_THREAD handle,PTHREAD_START_ROUTINE thProc,void* thData)
{
    MSG_ID_T     sts=0;
    ENT_TH_CTX*  thCtx=NULL;
    THREAD_DB*   tmp=NULL;
    HANDLE       tmpHandle;
    if(tid != NULL)
    {
        *tid = NULL;
    }
    if(thProc==NULL)
    {
        IENT_LOG_ERROR("handle is null\n");
        return ENT_THRD_INVALID_ARGUMENT;
    }
    sts = iENT_ThreadBeginCall(handle, &thCtx);
    if(sts < 0)
    {
        IENT_LOG_ERROR("break handle\n");
        return sts;
    }
    tmp=(THREAD_DB*)malloc(sizeof(THREAD_DB));
    if(tmp==NULL)
    {
         IENT_LOG_ERROR("UTL_Malloc failed.\n");
         iENT_ThreadEndCall(thCtx);
         return ENT_THRD_ALLOC_FAILED;
    }
    memset(tmp,0,sizeof(THREAD_DB));
    
     tmp->thProc = thProc;
     tmp->thData = thData;
     tmp->startLock = NULL;
     tmp->startCv = NULL;
     sts = UTL_LockInit(&tmp->startLock, "ent-thread-start");
     if(sts < 0)
     {
        free(tmp);
        iENT_ThreadEndCall(thCtx);
        return ENT_THRD_CREATE_FAILED;
     }
     sts = UTL_CVInit(&tmp->startCv, "ent-thread-start");
     if(sts < 0)
     {
        (void)iENT_ThreadRecordDestroySync(tmp);
        free(tmp);
        iENT_ThreadEndCall(thCtx);
        return ENT_THRD_CREATE_FAILED;
     }
     tmp->startState = ENT_THREAD_START_PENDING_E;
     tmpHandle = CreateThread(NULL,0,iENT_ThreadProc,tmp,0,&tmp->thId);
     if(tmpHandle == NULL)
     {
        IENT_LOG_ERROR("CreateThread failed,error code %u\n",GetLastError());
        (void)iENT_ThreadRecordDestroySync(tmp);
        free(tmp);
        iENT_ThreadEndCall(thCtx);
        return ENT_THRD_CREATE_FAILED;
     }
     tmp->thHandle = tmpHandle;
     tmp->tag = ENT_TH_TAG;
     UTL_LockEnter(thCtx->dllLock);
     sts = UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)tmp);
     UTL_LockLeave(thCtx->dllLock);
      if(sts < 0)
      {
         UTL_LockEnter(tmp->startLock);
         tmp->startState = ENT_THREAD_START_ABORT_E;
         UTL_LockLeave(tmp->startLock);
         UTL_CVWakeAll(tmp->startCv);
         WaitForSingleObject(tmp->thHandle, INFINITE);
         CloseHandle(tmp->thHandle);
         tmp->thHandle = NULL;
         tmp->thId = 0;
         tmp->tag = 0x0;
         (void)iENT_ThreadRecordDestroySync(tmp);
         free(tmp);
        iENT_ThreadEndCall(thCtx);
         return ENT_THRD_CREATE_FAILED;
      }
      if(tid!=NULL)
     {
         *tid = tmp;
     }
      UTL_LockEnter(tmp->startLock);
      if(tmp->startState == ENT_THREAD_START_PENDING_E)
      {
         tmp->startState = ENT_THREAD_START_RUN_E;
      }
      UTL_LockLeave(tmp->startLock);
      UTL_CVWakeAll(tmp->startCv);
    iENT_ThreadEndCall(thCtx);
    return ENT_SYS_NORMAL;
}

ENT_PUBLIC MSG_ID_T ENT_ThreadWaitById(ENT_THREAD_ID* tid,ENT_THREAD handle,int ms)
{
    MSG_ID_T     sts    = 0;
    MSG_ID_T     reSts  = 0;
    THREAD_DB*   thDb   = NULL;
    DLL_D_HDR*   tmpHdr = NULL;
    DWORD        ret;
    ENT_TH_CTX*  thCtx = NULL;
    DWORD        waitTm = 0;
    int          startFailed = 0;

    if(tid==NULL || handle==NULL)
    {
        IENT_LOG_ERROR("arguments is invalid\n");
        return ENT_THRD_INVALID_ARGUMENT;
    }

    sts = iENT_ThreadBeginCall(handle, &thCtx);
    if(sts < 0)
    {
        IENT_LOG_ERROR("break handle\n");
        return sts;
    }

    UTL_LockEnter(thCtx->dllLock);
    thDb = (THREAD_DB*)*tid;
    if(thDb==NULL || thDb->tag != ENT_TH_TAG)
    {
        UTL_LockLeave(thCtx->dllLock);
        IENT_LOG_ERROR("break tid\n");
        iENT_ThreadEndCall(thCtx);
        return ENT_THRD_NOT_FOUND;
    }
    if(thDb->thId == GetCurrentThreadId())
    {
        UTL_LockLeave(thCtx->dllLock);
        iENT_ThreadEndCall(thCtx);
        return ENT_THRD_IN_USE;
    }
    sts = UTL_DllRemCurr(&thDb->dllLnk,&tmpHdr);
    if(sts < 0)
    {
        UTL_LockLeave(thCtx->dllLock);
        iENT_ThreadEndCall(thCtx);
        return ENT_THRD_NOT_FOUND;
    }
    *tid = NULL;
    UTL_LockLeave(thCtx->dllLock);
    
    if(thDb->thHandle)
    {
        waitTm = (ms<=0) ? INFINITE : (DWORD)ms;
        ret = WaitForSingleObject(thDb->thHandle,waitTm);
        switch(ret)
        {
            case WAIT_OBJECT_0: 
                reSts = ENT_SYS_NORMAL;
                break;
            case WAIT_TIMEOUT:
                UTL_LockEnter(thCtx->dllLock);
                UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)thDb);
                *tid = thDb;
                UTL_LockLeave(thCtx->dllLock);
                iENT_ThreadEndCall(thCtx);
                return ENT_THRD_WAIT_TIMEOUT;
            case WAIT_FAILED:
                IENT_LOG_ERROR("WaitForSingleObject ret [%d],err [%d]\n",ret,GetLastError());
                UTL_LockEnter(thCtx->dllLock);
                UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)thDb);
                *tid = thDb;
                UTL_LockLeave(thCtx->dllLock);
                iENT_ThreadEndCall(thCtx);
                return ENT_THRD_WAIT_FAILED;
            default:
                IENT_LOG_ERROR("WaitForSingleObject ret [%d],err [%d]\n",ret,GetLastError());
                UTL_LockEnter(thCtx->dllLock);
                UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)thDb);
                *tid = thDb;
                UTL_LockLeave(thCtx->dllLock);
                iENT_ThreadEndCall(thCtx);
                return ENT_THRD_WAIT_FAILED;
        }
        iENT_ThreadTestJoined(thDb->thHandle);
        CloseHandle(thDb->thHandle);
        thDb->thHandle = NULL;
        thDb->thId = 0;
    }
    if(thDb->startFailed)
    {
        startFailed = 1;
    }
    sts = iENT_ThreadRecordDestroySync(thDb);
    if(sts < 0)
    {
        UTL_LockEnter(thCtx->dllLock);
        UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)thDb);
        *tid = thDb;
        UTL_LockLeave(thCtx->dllLock);
        iENT_ThreadEndCall(thCtx);
        return sts;
    }
    thDb->tag  = 0x0;
    free(thDb);
    iENT_ThreadTestReaped();
    iENT_ThreadEndCall(thCtx);
    return startFailed ? ENT_THRD_CREATE_FAILED : reSts;
}

ENT_PUBLIC MSG_ID_T ENT_ThreadClose(ENT_THREAD handle)
{
    MSG_ID_T     sts=0;
    ENT_TH_CTX*  thCtx = NULL;
    THREAD_DB*   thDb  = NULL;
    DLL_D_HDR*   tmp;
    int          startFailed = 0;
#ifdef _WIN32
    DWORD        waitSts;
#endif
    
    if(handle==NULL)
    {
        IENT_LOG_ERROR("handle is null\n");
        return ENT_THRD_INVALID_ARGUMENT;
    }
    thCtx=(ENT_TH_CTX*)handle;
    if(thCtx->tag != ENT_TH_TAG)
    {
        IENT_LOG_ERROR("break handle\n");
        return ENT_THRD_INVALID_HANDLE;
    }
    if(UTL_LockEnter(thCtx->dllLock) < 0)
    {
        return ENT_THRD_LOCK_FAILED;
    }
    if(thCtx->tag != ENT_TH_TAG || thCtx->state != ENT_TH_STATE_ACTIVE_E)
    {
        UTL_LockLeave(thCtx->dllLock);
        return ENT_THRD_INVALID_HANDLE;
    }
    if(iENT_ThreadHasCurrentThread(thCtx))
    {
        UTL_LockLeave(thCtx->dllLock);
        return ENT_THRD_IN_USE;
    }
    thCtx->state = ENT_TH_STATE_CLOSING_E;
    while(thCtx->activeCalls > 0)
    {
        sts = UTL_CVWait(thCtx->lifecycleCV,thCtx->dllLock,-1,RW_WRITE_E);
        if(sts < 0)
        {
            thCtx->state = ENT_TH_STATE_ACTIVE_E;
            UTL_LockLeave(thCtx->dllLock);
            return ENT_THRD_LOCK_FAILED;
        }
    }
    UTL_LockLeave(thCtx->dllLock);
    while(1)
    {
        UTL_LockEnter(thCtx->dllLock);
        sts = UTL_DllRemHead(&thCtx->dllHeader,&tmp);
        UTL_LockLeave(thCtx->dllLock);
        if(sts != 0)
        {
            break;
        }
        thDb = (THREAD_DB*)tmp;
        if(thDb->thHandle)
        {
            iENT_ThreadTestCloseJoin();
            waitSts = WaitForSingleObject(thDb->thHandle, INFINITE);
            if(waitSts != WAIT_OBJECT_0)
            {
                IENT_LOG_ERROR("WaitForSingleObject failed,error [%lu]\n", GetLastError());
                UTL_LockEnter(thCtx->dllLock);
                UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)thDb);
                thCtx->state = ENT_TH_STATE_ACTIVE_E;
                UTL_LockLeave(thCtx->dllLock);
                return ENT_THRD_WAIT_FAILED;
            }
            iENT_ThreadTestJoined(thDb->thHandle);
            CloseHandle(thDb->thHandle);
            thDb->thHandle = NULL;
            thDb->thId = 0;
        }
        if(thDb->startFailed)
        {
            startFailed = 1;
        }
        sts = iENT_ThreadRecordDestroySync(thDb);
        if(sts < 0)
        {
            UTL_LockEnter(thCtx->dllLock);
            UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)thDb);
            thCtx->state = ENT_TH_STATE_ACTIVE_E;
            UTL_LockLeave(thCtx->dllLock);
            return sts;
        }
        thDb->tag = 0x0;
        free(thDb);
        iENT_ThreadTestReaped();
    }
    if(startFailed)
    {
        UTL_LockEnter(thCtx->dllLock);
        thCtx->state = ENT_TH_STATE_ACTIVE_E;
        UTL_LockLeave(thCtx->dllLock);
        return ENT_THRD_CREATE_FAILED;
    }
    UTL_LockEnter(thCtx->dllLock);
    thCtx->state = ENT_TH_STATE_CLOSED_E;
    UTL_LockLeave(thCtx->dllLock);
    sts = iENT_ThreadContextDestroySync(thCtx);
    if(sts < 0)
    {
        UTL_LockEnter(thCtx->dllLock);
        thCtx->state = ENT_TH_STATE_ACTIVE_E;
        UTL_LockLeave(thCtx->dllLock);
        return sts;
    }
    thCtx->tag = 0x0;
    free(handle); 
    return ENT_SYS_NORMAL;
}
#else
ENT_PUBLIC MSG_ID_T ENT_ThreadDetachCreate(ENT_THREAD handle,PTHREAD_START_ROUTINE thProc,void* thData)
{
    MSG_ID_T       sts=0;
    ENT_TH_CTX*    thCtx=NULL;
    pthread_t      thId;
    int            s;
    pthread_attr_t thAttr;
    
    if(thProc==NULL)
    {
        IENT_LOG_ERROR("thread handle is null\n");
        return ENT_THRD_INVALID_ARGUMENT;
    }
    sts = iENT_ThreadBeginCall(handle, &thCtx);
    if(sts < 0)
    {
        IENT_LOG_ERROR("break handle\n");
        return sts;
    }
    s = pthread_attr_init(&thAttr);
    if (s != 0)
    {
        IENT_LOG_ERROR("pthread_attr_init failed,error [%d]->[%s]\n",s,strerror(s));
        iENT_ThreadEndCall(thCtx);
        return ENT_THRD_ATTR_FAILED;
    }
    s = pthread_attr_setdetachstate(&thAttr, PTHREAD_CREATE_DETACHED);
    if (s != 0)
    {
        IENT_LOG_ERROR("pthread_attr_setdetachstate failed,error [%d]->[%s]\n",s,strerror(s));
        pthread_attr_destroy(&thAttr);
        iENT_ThreadEndCall(thCtx);
        return ENT_THRD_ATTR_FAILED;
    }
    s = pthread_create(&thId, &thAttr, thProc, thData); 
     if(s != 0)
     {
        IENT_LOG_ERROR("pthread_create failed,error [%d] ->[%s]\n",s,strerror(s));
        pthread_attr_destroy(&thAttr);
        iENT_ThreadEndCall(thCtx);
         return ENT_THRD_CREATE_FAILED;
     }
     IENT_LOG_PRINT("pthread_create sucessful,thread id is %ld\n",thId);
     s = pthread_attr_destroy(&thAttr);
     if(s != 0)
     {
        IENT_LOG_WARN("pthread_attr_destroy failed,error [%d]->[%s]\n",s,strerror(s));
     }
    iENT_ThreadEndCall(thCtx);
    return ENT_SYS_NORMAL;
}

ENT_PUBLIC MSG_ID_T ENT_ThreadCreate(ENT_THREAD_ID* tid,ENT_THREAD handle,PTHREAD_START_ROUTINE thProc,void* thData)
{
    MSG_ID_T       sts=0;
    ENT_TH_CTX*    thCtx=NULL;
    THREAD_DB*     tmp=NULL;
    int            s;
    
    if(tid != NULL)
    {
        *tid = NULL;
    }
    if(thProc==NULL)
    {
        IENT_LOG_ERROR("handle is null\n");
        return ENT_THRD_INVALID_ARGUMENT;
    }
    sts = iENT_ThreadBeginCall(handle, &thCtx);
    if(sts < 0)
    {
        IENT_LOG_ERROR("break handle\n");
        return sts;
    }
    tmp=(THREAD_DB*)malloc(sizeof(THREAD_DB));
    if(tmp==NULL)
    {
         IENT_LOG_ERROR("malloc failed.\n");
         iENT_ThreadEndCall(thCtx);
         return ENT_THRD_ALLOC_FAILED;
    }
    memset(tmp,0,sizeof(THREAD_DB));
    tmp->thProc = thProc;
    tmp->thData = thData;
    tmp->finished = false;
    tmp->startState = ENT_THREAD_START_PENDING_E;
    sts = UTL_LockInit(&tmp->doneLock, "ent-thread-done");
    if(sts < 0)
    {
        IENT_LOG_ERROR("UTL_LockInit failed,sts [%d].\n",sts);
        free(tmp);
        iENT_ThreadEndCall(thCtx);
        return ENT_THRD_CREATE_FAILED;
    }
    sts = UTL_CVInit(&tmp->doneCv, "ent-thread-done");
    if(sts < 0)
    {
        IENT_LOG_ERROR("UTL_CVInit failed,sts [%d].\n",sts);
        (void)iENT_ThreadRecordDestroySync(tmp);
        free(tmp);
        iENT_ThreadEndCall(thCtx);
        return ENT_THRD_CREATE_FAILED;
    }
    s = pthread_create(&tmp->thId, NULL, iENT_ThreadProc, tmp); 
    if(s != 0)
    {
       IENT_LOG_ERROR("pthread_create failed,error [%d] ->[%s]\n",s,strerror(s));
       (void)iENT_ThreadRecordDestroySync(tmp);
       free(tmp);
       iENT_ThreadEndCall(thCtx);
       return ENT_THRD_CREATE_FAILED;
    }
    tmp->thHandle = NULL;
    tmp->tag = ENT_TH_TAG;
    UTL_LockEnter(thCtx->dllLock);
    sts = UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)tmp);
    UTL_LockLeave(thCtx->dllLock);
    if(sts < 0)
    {
        UTL_LockEnter(tmp->doneLock);
        tmp->startState = ENT_THREAD_START_ABORT_E;
        UTL_CVWakeAll(tmp->doneCv);
        UTL_LockLeave(tmp->doneLock);
        pthread_join(tmp->thId,NULL);
        (void)iENT_ThreadRecordDestroySync(tmp);
        tmp->thId = 0;
        tmp->tag = 0x0;
        free(tmp);
        iENT_ThreadEndCall(thCtx);
        return ENT_THRD_CREATE_FAILED;
    }
    if(tid!=NULL)
    {
       *tid = tmp;
    }
    UTL_LockEnter(tmp->doneLock);
    if(tmp->startState == ENT_THREAD_START_PENDING_E)
    {
        tmp->startState = ENT_THREAD_START_RUN_E;
    }
    UTL_CVWakeAll(tmp->doneCv);
    UTL_LockLeave(tmp->doneLock);
    iENT_ThreadEndCall(thCtx);
    return ENT_SYS_NORMAL;
}

ENT_PUBLIC MSG_ID_T ENT_ThreadWaitById(ENT_THREAD_ID* tid,ENT_THREAD handle,int ms)
{
    MSG_ID_T     sts = 0;
    THREAD_DB*   thDb  = NULL;
    DLL_D_HDR*   tmpHdr = NULL;
    ENT_TH_CTX*  thCtx=NULL;
    void*        retVal=NULL;
    int          s;
    int          startFailed = 0;

    if(tid == NULL || handle==NULL)
    {
        IENT_LOG_ERROR("thread wait argument is null\n");
        return ENT_THRD_INVALID_ARGUMENT;
    }
    sts = iENT_ThreadBeginCall(handle, &thCtx);
    if(sts < 0)
    {
        IENT_LOG_ERROR("break handle\n");
        return sts;
    }
    UTL_LockEnter(thCtx->dllLock);
    thDb = (THREAD_DB*)*tid;
    if(thDb==NULL || thDb->tag != ENT_TH_TAG)
    {
        UTL_LockLeave(thCtx->dllLock);
        IENT_LOG_ERROR("break tid\n");
        iENT_ThreadEndCall(thCtx);
        return ENT_THRD_NOT_FOUND;
    }
    if(pthread_equal(thDb->thId, pthread_self()) != 0)
    {
        UTL_LockLeave(thCtx->dllLock);
        iENT_ThreadEndCall(thCtx);
        return ENT_THRD_IN_USE;
    }
    sts = UTL_DllRemCurr(&thDb->dllLnk,&tmpHdr);
    if(sts < 0)
    {
        UTL_LockLeave(thCtx->dllLock);
        iENT_ThreadEndCall(thCtx);
        return ENT_THRD_NOT_FOUND;
    }
    *tid = NULL;
    UTL_LockLeave(thCtx->dllLock);

    if(thDb->thId)
    {
        UTL_LockEnter(thDb->doneLock);
        if(ms <= 0)
        {
            while(!thDb->finished)
            {
                sts = UTL_CVWaitForever(thDb->doneCv, thDb->doneLock, RW_WRITE_E);
                if(sts < 0)
                {
                    UTL_LockLeave(thDb->doneLock);
                    IENT_LOG_WARN("UTL_CVWaitForever failed [%d]\n",sts);
                    UTL_LockEnter(thCtx->dllLock);
                    UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)thDb);
                    *tid = thDb;
                    UTL_LockLeave(thCtx->dllLock);
                    iENT_ThreadEndCall(thCtx);
                    return ENT_THRD_WAIT_FAILED;
                }
            }
        }
        else
        {
            int64_t deadline = iENT_ThreadNowMs() + (int64_t)ms;
            while(!thDb->finished)
            {
                int64_t remaining = deadline - iENT_ThreadNowMs();
                if(remaining <= 0)
                {
                    UTL_LockLeave(thDb->doneLock);
                    UTL_LockEnter(thCtx->dllLock);
                    UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)thDb);
                    *tid = thDb;
                    UTL_LockLeave(thCtx->dllLock);
                    iENT_ThreadEndCall(thCtx);
                    return ENT_THRD_WAIT_TIMEOUT;
                }
                sts = UTL_CVWaitFor(thDb->doneCv, thDb->doneLock, (int)remaining, RW_WRITE_E);
                if(sts == ENT_UTHD_WAIT_TIMEOUT)
                {
                    continue;
                }
                if(sts < 0)
                {
                    UTL_LockLeave(thDb->doneLock);
                    IENT_LOG_WARN("UTL_CVWaitFor failed [%d]\n",sts);
                    UTL_LockEnter(thCtx->dllLock);
                    UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)thDb);
                    *tid = thDb;
                    UTL_LockLeave(thCtx->dllLock);
                    iENT_ThreadEndCall(thCtx);
                    return ENT_THRD_WAIT_FAILED;
                }
            }
        }
        UTL_LockLeave(thDb->doneLock);
        s = pthread_join(thDb->thId,&retVal);
        if(s!=0)
        {
            IENT_LOG_WARN("join,error [%d]->[%s]\n",s,strerror(s));
            UTL_LockEnter(thCtx->dllLock);
            UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)thDb);
            *tid = thDb;
            UTL_LockLeave(thCtx->dllLock);
            iENT_ThreadEndCall(thCtx);
            return ENT_THRD_WAIT_FAILED;
        }
        iENT_ThreadTestJoined(retVal);
        thDb->thHandle = NULL;
        thDb->thId = 0;
    }
    if(thDb->startFailed)
    {
        startFailed = 1;
    }
    sts = iENT_ThreadRecordDestroySync(thDb);
    if(sts < 0)
    {
        UTL_LockEnter(thCtx->dllLock);
        UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)thDb);
        *tid = thDb;
        UTL_LockLeave(thCtx->dllLock);
        iENT_ThreadEndCall(thCtx);
        return sts;
    }
    thDb->tag = 0x0;
    free(thDb);
    iENT_ThreadTestReaped();
    iENT_ThreadEndCall(thCtx);
    return startFailed ? ENT_THRD_CREATE_FAILED : ENT_SYS_NORMAL;
}

ENT_PUBLIC MSG_ID_T ENT_ThreadClose(ENT_THREAD handle)
{
    MSG_ID_T     sts=0;
    ENT_TH_CTX*  thCtx = NULL;
    THREAD_DB*   thDb  = NULL;
    DLL_D_HDR*   tmp;
    void*        retVal = NULL;
    int          startFailed = 0;
    
    if(handle==NULL)
    {
        IENT_LOG_ERROR("thread close handle is null\n");
        return ENT_THRD_INVALID_ARGUMENT;
    }
    thCtx=(ENT_TH_CTX*)handle;
    if(thCtx->tag != ENT_TH_TAG)
    {
        IENT_LOG_ERROR("break handle\n");
        return ENT_THRD_INVALID_HANDLE;
    }
    if(UTL_LockEnter(thCtx->dllLock) < 0)
    {
        return ENT_THRD_LOCK_FAILED;
    }
    if(thCtx->tag != ENT_TH_TAG || thCtx->state != ENT_TH_STATE_ACTIVE_E)
    {
        UTL_LockLeave(thCtx->dllLock);
        return ENT_THRD_INVALID_HANDLE;
    }
    if(iENT_ThreadHasCurrentThread(thCtx))
    {
        UTL_LockLeave(thCtx->dllLock);
        return ENT_THRD_IN_USE;
    }
    thCtx->state = ENT_TH_STATE_CLOSING_E;
    while(thCtx->activeCalls > 0)
    {
        sts = UTL_CVWait(thCtx->lifecycleCV,thCtx->dllLock,-1,RW_WRITE_E);
        if(sts < 0)
        {
            thCtx->state = ENT_TH_STATE_ACTIVE_E;
            UTL_LockLeave(thCtx->dllLock);
            return ENT_THRD_LOCK_FAILED;
        }
    }
    UTL_LockLeave(thCtx->dllLock);
    while(1)
    {
        UTL_LockEnter(thCtx->dllLock);
        sts = UTL_DllRemHead(&thCtx->dllHeader,&tmp);
        UTL_LockLeave(thCtx->dllLock);
        if(sts != 0)
        {
            break;
        }
        thDb = (THREAD_DB*)tmp;
        UTL_LockEnter(thDb->doneLock);
        iENT_ThreadTestCloseJoin();
        while(!thDb->finished)
        {
            sts = UTL_CVWaitForever(thDb->doneCv, thDb->doneLock, RW_WRITE_E);
            if(sts < 0)
            {
                UTL_LockLeave(thDb->doneLock);
                IENT_LOG_WARN("UTL_CVWaitForever failed [%d]\n",sts);
                UTL_LockEnter(thCtx->dllLock);
                UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)thDb);
                thCtx->state = ENT_TH_STATE_ACTIVE_E;
                UTL_LockLeave(thCtx->dllLock);
                return ENT_THRD_WAIT_FAILED;
            }
        }
        UTL_LockLeave(thDb->doneLock);
        if(thDb->thId)
        {
            sts = pthread_join(thDb->thId,&retVal);
            if(sts != 0)
            {
                IENT_LOG_ERROR("pthread_join failed,error [%d]->[%s]\n",sts,strerror(sts));
                UTL_LockEnter(thCtx->dllLock);
                UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)thDb);
                thCtx->state = ENT_TH_STATE_ACTIVE_E;
                UTL_LockLeave(thCtx->dllLock);
                return ENT_THRD_WAIT_FAILED;
            }
            iENT_ThreadTestJoined(retVal);
            thDb->thHandle = NULL;
            thDb->thId = 0;
        }
        if(thDb->startFailed)
        {
            startFailed = 1;
        }
        sts = iENT_ThreadRecordDestroySync(thDb);
        if(sts < 0)
        {
            UTL_LockEnter(thCtx->dllLock);
            UTL_DllInsHead(&thCtx->dllHeader,(DLL_D_HDR*)thDb);
            thCtx->state = ENT_TH_STATE_ACTIVE_E;
            UTL_LockLeave(thCtx->dllLock);
            return sts;
        }
        thDb->tag = 0x0;
        free(thDb);
        iENT_ThreadTestReaped();
    }
    if(startFailed)
    {
        UTL_LockEnter(thCtx->dllLock);
        thCtx->state = ENT_TH_STATE_ACTIVE_E;
        UTL_LockLeave(thCtx->dllLock);
        return ENT_THRD_CREATE_FAILED;
    }
    UTL_LockEnter(thCtx->dllLock);
    thCtx->state = ENT_TH_STATE_CLOSED_E;
    UTL_LockLeave(thCtx->dllLock);
    sts = iENT_ThreadContextDestroySync(thCtx);
    if(sts < 0)
    {
        UTL_LockEnter(thCtx->dllLock);
        thCtx->state = ENT_TH_STATE_ACTIVE_E;
        UTL_LockLeave(thCtx->dllLock);
        return sts;
    }
    thCtx->tag = 0x0;
    free(handle);  
    return ENT_SYS_NORMAL;
}
#endif

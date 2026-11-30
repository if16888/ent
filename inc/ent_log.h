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
#ifndef  _ENT_LOG_H_
#define  _ENT_LOG_H_

#include <stddef.h>
#include <stdint.h>

#include "ent_comm.h"
#include "ent_msg.h"
#include "ent_types.h"

typedef void*  ENT_LOG;
typedef struct ENT_LOG_CTX_TAG*  ENT_LOG_CTX;

typedef enum
{
    ENT_LOG_DEBUG_E = 0x01,
    ENT_LOG_PATH_E,
    ENT_LOG_MAX_E,
    ENT_LOG_BUFFER_E,
    ENT_LOG_LEVEL_E,
    ENT_LOG_FLUSH_BATCH_E,
    ENT_LOG_FLUSH_INTERVAL_E,
    ENT_LOG_BUFFER_LIMIT_E,
} ENT_LOG_OPTIONS_E;

typedef struct
{
    size_t queuedBytes;
    size_t limitBytes;
    uint64_t rejectedMessages;
} ENT_LOG_BUFFER_STATS_T;

typedef enum
{
    LOG_LEV_FATAL_E = 0x0,
    LOG_LEV_ERROR_E,
    LOG_LEV_WARN_E,
    LOG_LEV_INFO_E,
    LOG_LEV_DEBUG_E,
}ENT_LOG_LEV_E;

#ifdef __cplusplus
extern "C" {
#endif

/* Repeat init returns ENT_LOG_NON_FATAL; service init is not reference counted. */
ENT_PUBLIC MSG_ID_T  ENT_LogInit(void);

/* Service close returns ENT_LOG_IN_USE while registered handles or explicit
 * contexts remain. After successful close, direct registration requires init. */
ENT_PUBLIC MSG_ID_T  ENT_LogClose(void);

/* Requires an initialized service; otherwise ENT_LOG_NOT_INITIALIZED.
 * Output-only slot: cleared on failure; close any live handle before reusing it. */
ENT_PUBLIC MSG_ID_T  ENT_LogInitHandle(ENT_LOG* pLogHandle,const char* moduleName,const char* logPath);

/*
 * Explicit-context APIs only operate on handles owned by the same context.
 * A handle becomes context-owned when it is created by ENT_LogCtxInitHandle().
 * ENT_LogCtxSetOption(), ENT_LogCtxCloseHandle(), and ENT_LogCtx* write APIs
 * reject empty contexts, foreign handles, default handles, and non-context
 * explicit handles with ENT_LOG_BAD_HANDLE. Use the non-context ENT_Log* APIs
 * for default handles and handles created by ENT_LogInitHandle().
 */
/* Requires an initialized service; otherwise ENT_LOG_NOT_INITIALIZED.
 * Writes *pCtx only on success. */
ENT_PUBLIC MSG_ID_T  ENT_LogCtxInit(ENT_LOG_CTX* pCtx);

/* Close drains entered ctx calls; callers must prevent new calls once close begins.
 * ENT_SYS_NORMAL, ENT_LOG_PATH_FAILED and ENT_LOG_IO_FAILED mean the context
 * and its owned handle have completed release. Clear owner slots and discard
 * aliases, even when reporting an error. ENT_LOG_THREAD_FAILED retains the
 * context for a later close retry. ENT_LOG_IN_USE requires synchronization
 * with the closing owner; BAD_HANDLE / NOT_INITIALIZED require diagnosis.
 * See example/log_ctx_close.h for an owner-side pointer-clearing helper. */
ENT_PUBLIC MSG_ID_T  ENT_LogCtxClose(ENT_LOG_CTX ctx);

/* Output-only slot, cleared on failure. One initializer may own a context. */
ENT_PUBLIC MSG_ID_T  ENT_LogCtxInitHandle(ENT_LOG_CTX ctx,ENT_LOG* pLogHandle,const char* moduleName,const char* logPath);

ENT_PUBLIC MSG_ID_T  ENT_LogCtxSetOption(ENT_LOG_CTX ctx,ENT_LOG logHandle,ENT_LOG_OPTIONS_E option,const void* arg);

/* The terminal close statuses above release only the owned log handle.
 * Discard its aliases; the context remains valid for a new handle.
 * THREAD_FAILED retains the handle for close retry; diagnose other errors
 * as for ENT_LogCtxClose. */
ENT_PUBLIC MSG_ID_T  ENT_LogCtxCloseHandle(ENT_LOG_CTX ctx,ENT_LOG logHandle);

ENT_PUBLIC MSG_ID_T  ENT_LogCtxRaw(ENT_LOG_CTX ctx,ENT_LOG logHandle,const char* format,...);

ENT_PUBLIC MSG_ID_T  ENT_LogCtxFatal(ENT_LOG_CTX ctx,ENT_LOG logHandle,const char* format,...);

ENT_PUBLIC MSG_ID_T  ENT_LogCtxError(ENT_LOG_CTX ctx,ENT_LOG logHandle,const char* format,...);

ENT_PUBLIC MSG_ID_T  ENT_LogCtxWarn(ENT_LOG_CTX ctx,ENT_LOG logHandle,const char* format,...);

ENT_PUBLIC MSG_ID_T  ENT_LogCtxPrint(ENT_LOG_CTX ctx,ENT_LOG logHandle,const char* format,...);

ENT_PUBLIC MSG_ID_T  ENT_LogCtxDebug(ENT_LOG_CTX ctx,ENT_LOG logHandle,const char* format,...);

/*
 * Runtime flush options: a successful FLUSH_INTERVAL setting (int ms)
 * restarts the timed interval, including for an already pending batch.
 * Zero disables timed flushing. Repeated BUFFER=true preserves the
 * pending count and its time anchor. The setter does not synchronously
 * flush; normal batch, forced flush and close behavior remains unchanged.
 */
ENT_PUBLIC MSG_ID_T  ENT_LogSetOption(ENT_LOG logHandle,ENT_LOG_OPTIONS_E option,const void* arg);

/*
 * Buffered logging is bounded by ENT_LOG_BUFFER_LIMIT_E (size_t bytes).
 * When the limit is reached, writes are rejected with ENT_LOG_QUEUE_FULL.
 */
ENT_PUBLIC MSG_ID_T  ENT_LogGetBufferStats(ENT_LOG logHandle,ENT_LOG_BUFFER_STATS_T* stats);
ENT_PUBLIC MSG_ID_T  ENT_LogCtxGetBufferStats(ENT_LOG_CTX ctx,ENT_LOG logHandle,ENT_LOG_BUFFER_STATS_T* stats);

/* NORMAL, PATH_FAILED and IO_FAILED complete handle close; discard its
 * owner slot and aliases. NULL closes the default slot, which can be
 * initialized again. THREAD_FAILED retains the handle for close retry;
 * synchronize IN_USE and diagnose BAD_HANDLE / NOT_INITIALIZED. */
ENT_PUBLIC MSG_ID_T  ENT_LogCloseHandle(ENT_LOG logHandle);

/*
 * Write APIs (ENT_LogRaw and the level-based variants below) report I/O
 * failures through the return value. A failed rollover (date or path change)
 * still attempts to write the record once: if opening the destination fails,
 * it uses the previous file, or stderr when no file is open; later writes
 * retry the rollover. If the replacement opens but closing the previous
 * file fails, it uses the replacement. Synchronous writes report the error
 * immediately; buffered writes surface such failures at close. Callers must
 * not treat a negative result as "nothing was written" and resend a record.
 */
ENT_PUBLIC MSG_ID_T  ENT_LogRaw(ENT_LOG logHandle,const char* format,...);

ENT_PUBLIC MSG_ID_T  ENT_LogFatal(ENT_LOG logHandle,const char* format,...);

ENT_PUBLIC MSG_ID_T  ENT_LogError(ENT_LOG logHandle,const char* format,...);

ENT_PUBLIC MSG_ID_T  ENT_LogWarn(ENT_LOG logHandle,const char* format,...);

ENT_PUBLIC MSG_ID_T  ENT_LogPrint(ENT_LOG logHandle,const char* format,...);

ENT_PUBLIC MSG_ID_T  ENT_LogDebug(ENT_LOG logHandle,const char* format,...);

#ifdef __cplusplus
}
#endif

#ifdef _WIN32

#define ENT_LOG_FATAL(format,...) \
 do { \
    ENT_LogFatal(NULL,"Func [%s] Line [%d]," format,__FUNCTION__,__LINE__,##__VA_ARGS__);\
 }\
 while(0)
 
#define ENT_LOG_ERROR(format,...) \
 do { \
    ENT_LogError(NULL,"Func [%s] Line [%d]," format,__FUNCTION__,__LINE__,##__VA_ARGS__);\
 }\
 while(0)
 
#define ENT_LOG_WARN(format,...) \
 do { \
    ENT_LogWarn(NULL,"Func [%s] Line [%d]," format,__FUNCTION__,__LINE__,##__VA_ARGS__);\
 }\
 while(0)
 
#define ENT_LOG_PRINT(format,...) \
 do { \
    ENT_LogPrint(NULL,"Func [%s] Line [%d]," format,__FUNCTION__,__LINE__,##__VA_ARGS__);\
 }\
 while(0)
 
#define ENT_LOG_DEBUG(format,...) \
 do { \
    ENT_LogDebug(NULL,"Func [%s] Line [%d]," format,__FUNCTION__,__LINE__,##__VA_ARGS__);\
 }\
 while(0)
#else

#define ENT_LOG_FATAL(format,...) \
 do { \
    ENT_LogFatal(NULL,"Func [%s] Line [%d]," format,__func__,__LINE__,##__VA_ARGS__);\
 }\
 while(0)
 
#define ENT_LOG_ERROR(format,...) \
 do { \
    ENT_LogError(NULL,"Func [%s] Line [%d]," format,__func__,__LINE__,##__VA_ARGS__);\
 }\
 while(0)
 
#define ENT_LOG_WARN(format,...) \
 do { \
    ENT_LogWarn(NULL,"Func [%s] Line [%d]," format,__func__,__LINE__,##__VA_ARGS__);\
 }\
 while(0)
 
#define ENT_LOG_PRINT(format,...) \
 do { \
    ENT_LogPrint(NULL,"Func [%s] Line [%d]," format,__func__,__LINE__,##__VA_ARGS__);\
 }\
 while(0)
 
#define ENT_LOG_DEBUG(format,...) \
 do { \
    ENT_LogDebug(NULL,"Func [%s] Line [%d]," format,__func__,__LINE__,##__VA_ARGS__);\
 }\
 while(0)
#endif
#endif

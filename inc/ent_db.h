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
#ifndef _ENT_DB_H_
#define _ENT_DB_H_

#include <stddef.h>

#include "ent_comm.h"

/* Library build defaults. Backend-specific limits may be lower. */
#ifndef ENT_DB_MAX_PARAMS
#define ENT_DB_MAX_PARAMS 4096u
#endif
#ifndef ENT_DB_MAX_FIELD_BYTES
#define ENT_DB_MAX_FIELD_BYTES (16u * 1024u * 1024u)
#endif
#ifndef ENT_DB_MAX_INPUT_BYTES
#define ENT_DB_MAX_INPUT_BYTES (64u * 1024u * 1024u)
#endif

typedef enum DB_TYPE
{
  SQLITE_TYPE = 1,
  MYSQL_TYPE  = 2,
  MSSQL_TYPE  = 3,
  ORACLE_TYPE = 4,
  PGSQL_TYPE  = 5
} DB_TYPE;

typedef struct DB_READ_HEADER
{
    ENT_BOOL isFetchMore;// whether more rows are available
}DB_READ_HEADER;

/* Read result cells use NULL for SQL NULL and a non-NULL empty string for
 * empty text. Callback storage is borrowed only for the duration of the call. */
typedef void(* SqlResultCB)(char** fields,char** rowRes,long long rowNum,int columnNum,void* userData);

typedef enum ENT_DB_PARAM_TYPE_TAG
{
    ENT_DB_PARAM_TEXT_E   = 1,
    ENT_DB_PARAM_INT_E    = 2,
    ENT_DB_PARAM_INT64_E  = 3,
    ENT_DB_PARAM_DOUBLE_E = 4,
    ENT_DB_PARAM_NULL_E   = 5,
    ENT_DB_PARAM_BLOB_E   = 6
} ENT_DB_PARAM_TYPE;

/* BLOB_E with size 0 denotes an empty BLOB, even when data is NULL.
 * A nonzero size requires non-NULL data. Use NULL_E for SQL NULL. */
typedef struct ENT_DB_PARAM_TAG
{
    ENT_DB_PARAM_TYPE type;
    union
    {
        const char* text;
        int         i32;
        long long   i64;
        double      d64;
        struct
        {
            const void* data;
            size_t      size;
        } blob;
    } value;
} ENT_DB_PARAM;

/* Transaction modes. SQLite maps them to BEGIN [DEFERRED|IMMEDIATE|EXCLUSIVE];
 * MySQL and PostgreSQL use their ordinary transaction start because the mode
 * only governs SQLite lock acquisition. */
typedef enum ENT_DB_TXN_MODE_TAG
{
    ENT_DB_TXN_DEFERRED_E  = 0,
    ENT_DB_TXN_IMMEDIATE_E = 1,
    ENT_DB_TXN_EXCLUSIVE_E = 2
} ENT_DB_TXN_MODE;

typedef enum ENT_DB_SQLITE_JOURNAL_MODE_TAG
{
    ENT_DB_SQLITE_JOURNAL_DELETE_E   = 0,
    ENT_DB_SQLITE_JOURNAL_TRUNCATE_E = 1,
    ENT_DB_SQLITE_JOURNAL_PERSIST_E  = 2,
    ENT_DB_SQLITE_JOURNAL_MEMORY_E   = 3,
    ENT_DB_SQLITE_JOURNAL_WAL_E      = 4,
    ENT_DB_SQLITE_JOURNAL_OFF_E      = 5
} ENT_DB_SQLITE_JOURNAL_MODE;

typedef enum ENT_DB_SQLITE_SYNCHRONOUS_TAG
{
    ENT_DB_SQLITE_SYNC_OFF_E    = 0,
    ENT_DB_SQLITE_SYNC_NORMAL_E = 1,
    ENT_DB_SQLITE_SYNC_FULL_E   = 2,
    ENT_DB_SQLITE_SYNC_EXTRA_E  = 3
} ENT_DB_SQLITE_SYNCHRONOUS;

typedef enum ENT_DB_SQLITE_TEMP_STORE_TAG
{
    ENT_DB_SQLITE_TEMP_DEFAULT_E = 0,
    ENT_DB_SQLITE_TEMP_FILE_E    = 1,
    ENT_DB_SQLITE_TEMP_MEMORY_E  = 2
} ENT_DB_SQLITE_TEMP_STORE;

/* Apply only the fields selected by fields. A selected zero is a real
 * setting (for example synchronous=OFF), not an "unset" marker. */
#define ENT_DB_SQLITE_OPT_JOURNAL_MODE (1u << 0)
#define ENT_DB_SQLITE_OPT_SYNCHRONOUS  (1u << 1)
#define ENT_DB_SQLITE_OPT_TEMP_STORE   (1u << 2)
#define ENT_DB_SQLITE_OPT_BUSY_TIMEOUT (1u << 3)
#define ENT_DB_SQLITE_OPT_FOREIGN_KEYS (1u << 4)
#define ENT_DB_SQLITE_OPT_CACHE_SIZE   (1u << 5)
#define ENT_DB_SQLITE_OPT_ALL          ((1u << 6) - 1u)

/* Apply only the fields whose bit is set in fields. structSize must be
 * sizeof(ENT_DB_SQLITE_OPTIONS). Options are applied outside a transaction;
 * a partial failure can leave earlier options applied. */
typedef struct ENT_DB_SQLITE_OPTIONS_TAG
{
    unsigned int structSize;
    unsigned int fields;
    int journalMode;
    int synchronous;
    int tempStore;
    int busyTimeoutMs;
    int foreignKeys;
    /* Cache size in KiB. A positive value is converted to SQLite's negative
     * KiB form; a negative value is passed through unchanged. Zero is
     * rejected. Select ENT_DB_SQLITE_OPT_CACHE_SIZE to apply it. */
    int cacheSizeKib;
} ENT_DB_SQLITE_OPTIONS;

/* Selects the backend-specific payload in ENT_DB_OPTIONS.value. Add a new
 * kind and payload type for another backend without changing this wrapper. */
typedef enum ENT_DB_OPTION_KIND_TAG
{
    ENT_DB_OPTION_SQLITE_E = 1
} ENT_DB_OPTION_KIND;

typedef struct ENT_DB_OPTIONS_TAG
{
    unsigned int structSize;
    ENT_DB_OPTION_KIND kind;
    const void* value;
} ENT_DB_OPTIONS;

#ifdef __cplusplus
extern "C" {
#endif

ENT_PUBLIC MSG_ID_T  ENT_DbInit(void);

ENT_PUBLIC MSG_ID_T  ENT_DbClose(void);

/* Create-only: *pdbHandle MUST be initialized to NULL by the caller.
 * On success, ownership transfers to the caller. A non-NULL slot is rejected
 * without being dereferenced, closed, freed or overwritten. To replace an
 * existing handle, close it explicitly before creating another one.
 * Do not use an uninitialized local DB_HANDLE as the output argument. */
ENT_PUBLIC MSG_ID_T  ENT_DbInitHandle(DB_HANDLE* pdbHandle,
                      DB_TYPE dbType,
                      const char* host,
                      const char* database,
                      const char* user,
                      const char* passwd,
                      int  port);

ENT_PUBLIC MSG_ID_T  ENT_DbOpen(DB_HANDLE dbHandle);

ENT_PUBLIC MSG_ID_T  ENT_DbCloseHandle(DB_HANDLE* dbHandle);

ENT_PUBLIC MSG_ID_T  ENT_DbRead(DB_HANDLE dbHandle,const char* sql,SqlResultCB sqlCb,void* userData);

ENT_PUBLIC MSG_ID_T ENT_DbWrite(DB_HANDLE dbHandle,const char* sql,SqlResultCB sqlCb,void* userData);

/* Arrays/text/blob storage must remain valid until the call returns. Input
 * budget/count violations return ENT_DBS_BAD_PARAMS before opening/executing.
 * Both SQLite Params entry points require one preparable statement. Trailing
 * SQL separators, ordinary whitespace and comments are allowed. Otherwise
 * return ENT_DBS_PREPARE_FAILED before binding, stepping or calling back.
 * Text/blob fields are limited to ENT_DB_MAX_FIELD_BYTES. Materialized results
 * are limited to 1,048,576 cells / 64 MiB field payload including terminators;
 * excess results return ENT_DBS_ALLOC_FAILED without invoking the callback.
 * Truncated MySQL results or a mismatch between advertised/fetched row counts
 * return ENT_DBS_RESULT_FAILED without a callback.
 * Callbacks borrow storage only for their duration; do not retain pointers or
 * reenter the same handle. Owner synchronization must fence new calls from
 * close; close waits for already admitted operations and nulls the handle. */
ENT_PUBLIC MSG_ID_T ENT_DbReadParams(DB_HANDLE dbHandle,
                                     const char* sql,
                                     const ENT_DB_PARAM* params,
                                     size_t paramCount,
                                     SqlResultCB sqlCb,
                                     void* userData);

/* The SQLite single-statement requirement above also applies to writes.
 * SQLite write completion matches the raw direct-change
 * count contract: if the connection's total change count is unchanged
 * (e.g. ordinary DDL/transaction control), report zero; otherwise use the
 * direct change count. Rollback does not revise earlier callbacks.
 * Completion uses NULL matrices and zero columns. */
ENT_PUBLIC MSG_ID_T ENT_DbWriteParams(DB_HANDLE dbHandle,
                                      const char* sql,
                                      const ENT_DB_PARAM* params,
                                      size_t paramCount,
                                      SqlResultCB sqlCb,
                                      void* userData);

/* Transaction scope is caller-synchronized: the caller that issued Begin owns
 * the handle until Commit/Rollback. Concurrent operations on the same handle
 * are not fenced by these calls. Begin returns ENT_DBS_IN_USE if a transaction
 * is already active. Commit/Rollback return ENT_DBS_IN_USE without an active
 * transaction; a failed Commit/Rollback leaves the transaction active for a
 * retry or explicit rollback. ENT_DbCloseHandle rolls back an active
 * transaction before closing the backend. Do not mix raw BEGIN/COMMIT/
 * ROLLBACK statements with this API; ent only tracks transactions it began. */
ENT_PUBLIC MSG_ID_T ENT_DbBegin(DB_HANDLE dbHandle, ENT_DB_TXN_MODE mode);

ENT_PUBLIC MSG_ID_T ENT_DbCommit(DB_HANDLE dbHandle);

ENT_PUBLIC MSG_ID_T ENT_DbRollback(DB_HANDLE dbHandle);

/* Apply backend-specific session settings selected by options->kind. The
 * handle is opened if necessary. A transaction must not be active; this
 * returns ENT_DBS_IN_USE instead of changing a live transaction. A payload
 * for a different backend returns ENT_DBS_UNSUPPORTED. Invalid wrapper or
 * payload structSize, unknown kinds, unknown field bits and invalid values
 * return ENT_DBS_BAD_PARAMS. A failed PRAGMA returns ENT_DBS_EXEC_FAILED
 * after any earlier options in the same call have already been applied. */
ENT_PUBLIC MSG_ID_T ENT_DbSetOptions(DB_HANDLE dbHandle,
                                     const ENT_DB_OPTIONS* options);

#ifdef __cplusplus
}
#endif

#endif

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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include "ient_db.h"
#include "ient_comm.h"
#include "ent_msg.h"

#ifdef ENT_DB_TEST_HOOKS
static int sDbSqliteTestFailNextText;
static int sDbSqliteTestFailNextBusyTimeout;

void iENT_DbSqliteTestFailNextText(void)
{
    sDbSqliteTestFailNextText = 1;
}

void iENT_DbSqliteTestFailNextBusyTimeout(void)
{
    sDbSqliteTestFailNextBusyTimeout = 1;
}
#endif

#if !ENT_ENABLE_SQLITE || !ENT_SQLITE_FOUND
static MSG_ID_T iENT_DbBackendUnsupported(DB_TYPE dbType)
{
    IENT_LOG_ERROR("Database backend [%d] is not enabled in this build.\n",dbType);
    return ENT_DBS_UNSUPPORTED;
}
#endif

MSG_ID_T ENT_DbSqliteInit(DB_HANDLE dbHandle)
{
#if !ENT_ENABLE_SQLITE || !ENT_SQLITE_FOUND
    (void)dbHandle;
    return iENT_DbBackendUnsupported(SQLITE_TYPE);
#else
    int rc;
    DB_CFG* dbCfg = (DB_CFG*)dbHandle;

    if(dbHandle == NULL)
    {
        IENT_LOG_ERROR("Arguments are invalid.\n");
        return ENT_DBS_BAD_ARGUMENT;
    }
    if(dbCfg->dbType != SQLITE_TYPE)
    {
        IENT_LOG_ERROR("Arguments are invalid.\n");
        return ENT_DBS_BAD_HANDLE;
    }
    if(dbCfg->database == NULL)
    {
        IENT_LOG_ERROR("database name is invalid.\n");
        return ENT_DBS_BAD_ARGUMENT;
    }

    rc = sqlite3_open(dbCfg->database, &dbCfg->dbInstance.sqlite);
    if(rc)
    {
        IENT_LOG_ERROR("Can't open database:[%s]\n", sqlite3_errmsg(dbCfg->dbInstance.sqlite));
        sqlite3_close(dbCfg->dbInstance.sqlite);
        dbCfg->dbInstance.sqlite = NULL;
        return ENT_DBS_OPEN_FAILED;
    }
    dbCfg->isOpen = true;
    return ENT_SYS_NORMAL;
#endif
}

MSG_ID_T ENT_DbSqliteClose(DB_HANDLE dbHandle)
{
#if !ENT_ENABLE_SQLITE || !ENT_SQLITE_FOUND
    (void)dbHandle;
    return iENT_DbBackendUnsupported(SQLITE_TYPE);
#else
    DB_CFG* dbCfg = (DB_CFG*)dbHandle;
    if(dbHandle == NULL)
    {
        IENT_LOG_ERROR("Arguments are invalid.\n");
        return ENT_DBS_BAD_ARGUMENT;
    }

    if(dbCfg->dbType != SQLITE_TYPE)
    {
        IENT_LOG_ERROR("Arguments are invalid.\n");
        return ENT_DBS_BAD_HANDLE;
    }

    if(dbCfg->dbInstance.sqlite)
    {
        int rc = sqlite3_close(dbCfg->dbInstance.sqlite);
        if(rc != SQLITE_OK)
        {
            IENT_LOG_ERROR("sqlite close failed:[%d]->[%s]\n", rc, sqlite3_errstr(rc));
            return ENT_DBS_IN_USE;
        }
        dbCfg->dbInstance.sqlite = NULL;
    }
    dbCfg->isOpen = false;
    return ENT_SYS_NORMAL;
#endif
}

#if ENT_ENABLE_SQLITE && ENT_SQLITE_FOUND
typedef struct SQLITE_RESULT_TAG
{
    char** fields;
    char** rows;
    int columnCount;
    size_t rowCount;
    size_t rowCapacity;
    size_t payloadBytes;
} SQLITE_RESULT;

static void iENT_DbSqliteDefaultCb(char** fields,char** rowRes,long long rowNum,int columnNum,void* data)
{
    printf("Affect rows [%lld]\n", rowNum);
    if(fields == NULL || rowRes == NULL)
    {
        return;
    }

    int rowIdx = 0;
    int colIdx = 0;

    for(colIdx = 0; colIdx < columnNum; colIdx++)
    {
        printf("%s ", fields[colIdx] ? fields[colIdx] : "(null)");
    }
    printf("\n");

    for(rowIdx = 0; rowIdx < rowNum; rowIdx++)
    {
        for(colIdx = 0; colIdx < columnNum; colIdx++)
        {
            printf("%s ", rowRes[rowIdx * columnNum + colIdx] ?
                   rowRes[rowIdx * columnNum + colIdx] : "(null)");
        }
        printf("\n");
    }
    (void)data;
}

static void iENT_DbSqliteFreeResult(SQLITE_RESULT* result)
{
    if(result == NULL)
    {
        return;
    }

    if(result->rows != NULL)
    {
        size_t i;
        for(i = 0; i < result->rowCount * (size_t)result->columnCount; i++)
        {
            if(result->rows[i] != NULL)
            {
                free(result->rows[i]);
            }
        }
        free(result->rows);
    }

    if(result->fields != NULL)
    {
        free(result->fields);
    }
    memset(result, 0, sizeof(*result));
}

static MSG_ID_T iENT_DbSqliteAppendCell(SQLITE_RESULT* result,
                                         sqlite3_stmt* stmt,
                                         size_t rowIdx,
                                        int colIdx)
{
    int columnType = sqlite3_column_type(stmt, colIdx);
    const unsigned char* textValue = NULL;
    int byteCount = 0;
    char* copy = NULL;
    size_t allocationSize = 0;
    size_t newPayloadBytes = 0;

    if(columnType == SQLITE_NULL)
    {
        result->rows[rowIdx * (size_t)result->columnCount + (size_t)colIdx] = NULL;
        return ENT_SYS_NORMAL;
    }

#ifdef ENT_DB_TEST_HOOKS
    if(sDbSqliteTestFailNextText)
    {
        sDbSqliteTestFailNextText = 0;
    }
    else
#endif
    {
        textValue = sqlite3_column_text(stmt, colIdx);
    }
    if(textValue == NULL)
    {
        IENT_LOG_ERROR("sqlite cell text conversion failed.\n");
        return ENT_DBS_ALLOC_FAILED;
    }
    byteCount = sqlite3_column_bytes(stmt, colIdx);

    if(byteCount < 0)
    {
        byteCount = 0;
    }

    if((size_t)byteCount > ENT_DB_MAX_FIELD_BYTES ||
       !iENT_DbCheckedSizeAdd((size_t)byteCount, 1, &allocationSize) ||
       !iENT_DbCheckedSizeAdd(result->payloadBytes, allocationSize, &newPayloadBytes) ||
       newPayloadBytes > ENT_DB_MAX_RESULT_BYTES)
    {
        IENT_LOG_ERROR("sqlite result exceeds the payload limit.\n");
        return ENT_DBS_ALLOC_FAILED;
    }

    copy = (char*)malloc(allocationSize);
    if(copy == NULL)
    {
        IENT_LOG_ERROR("sqlite cell allocation failed.\n");
        return ENT_DBS_ALLOC_FAILED;
    }

    if(byteCount > 0 && textValue != NULL)
    {
        memcpy(copy, textValue, (size_t)byteCount);
    }
    copy[byteCount] = '\0';
    result->rows[rowIdx * (size_t)result->columnCount + (size_t)colIdx] = copy;
    result->payloadBytes = newPayloadBytes;
    return ENT_SYS_NORMAL;
}

static MSG_ID_T iENT_DbSqliteCollectRows(sqlite3* dbHandle,
                                         sqlite3_stmt* stmt,
                                         SqlResultCB userCb,
                                         void* userData)
{
    MSG_ID_T sts = ENT_SYS_NORMAL;
    SQLITE_RESULT result;
    size_t maxRows;
    int rc;

    memset(&result, 0, sizeof(result));
    result.columnCount = sqlite3_column_count(stmt);
    if(result.columnCount <= 0)
    {
        IENT_LOG_ERROR("sqlite column count failed.\n");
        return ENT_DBS_RESULT_FAILED;
    }
    maxRows = ENT_DB_MAX_RESULT_CELLS / (size_t)result.columnCount;

    while((rc = sqlite3_step(stmt)) == SQLITE_ROW)
    {
        int colIdx;
        char** newRows;
        size_t newCapacity;

        if(result.rowCount == result.rowCapacity)
        {
            size_t cellCount;
            size_t allocationSize;

            if(result.rowCapacity >= maxRows)
            {
                IENT_LOG_ERROR("sqlite result exceeds the materialization limit.\n");
                sts = ENT_DBS_ALLOC_FAILED;
                goto END_OF_ROUTINE;
            }
            /* Reserve complete rows without exceeding the cell budget. */
            if(result.rowCapacity == 0)
            {
                newCapacity = maxRows < 8 ? maxRows : 8;
            }
            else
            {
                newCapacity = result.rowCapacity > maxRows / 2 ?
                              maxRows : result.rowCapacity * 2;
            }
            if(!iENT_DbCheckedSizeMultiply(newCapacity, (size_t)result.columnCount, &cellCount) ||
               cellCount > ENT_DB_MAX_RESULT_CELLS ||
               !iENT_DbCheckedSizeMultiply(cellCount, sizeof(char*), &allocationSize))
            {
                IENT_LOG_ERROR("sqlite result exceeds the materialization limit.\n");
                sts = ENT_DBS_ALLOC_FAILED;
                goto END_OF_ROUTINE;
            }
            newRows = (char**)realloc(result.rows, allocationSize);
            if(newRows == NULL)
            {
                IENT_LOG_ERROR("sqlite result allocation failed.\n");
                sts = ENT_DBS_ALLOC_FAILED;
                goto END_OF_ROUTINE;
            }
            result.rows = newRows;
            memset(result.rows + result.rowCapacity * (size_t)result.columnCount,
                   0,
                   (newCapacity - result.rowCapacity) * (size_t)result.columnCount * sizeof(char*));
            result.rowCapacity = newCapacity;
        }

        if(result.fields == NULL)
        {
            result.fields = (char**)calloc((size_t)result.columnCount, sizeof(char*));
            if(result.fields == NULL)
            {
                IENT_LOG_ERROR("sqlite field allocation failed.\n");
                sts = ENT_DBS_ALLOC_FAILED;
                goto END_OF_ROUTINE;
            }
            for(colIdx = 0; colIdx < result.columnCount; colIdx++)
            {
                result.fields[colIdx] = (char*)sqlite3_column_name(stmt, colIdx);
            }
        }

        /* Include the current row in cleanup before any cell allocation. The
         * row storage is zeroed when the capacity grows, so unfilled cells
         * are safe to free if materialization fails partway through a row. */
        result.rowCount++;
        for(colIdx = 0; colIdx < result.columnCount; colIdx++)
        {
            sts = iENT_DbSqliteAppendCell(&result, stmt, result.rowCount - 1, colIdx);
            if(sts < 0)
            {
                goto END_OF_ROUTINE;
            }
        }
    }

    if(rc != SQLITE_DONE)
    {
        IENT_LOG_ERROR("sqlite step failed:[%d]->[%s]\n", rc, sqlite3_errmsg(dbHandle));
        sts = ENT_DBS_EXEC_FAILED;
        goto END_OF_ROUTINE;
    }

    if(result.rowCount > 0)
    {
        if(userCb != NULL)
        {
            userCb(result.fields, result.rows, (long long)result.rowCount, result.columnCount, userData);
        }
        else
        {
            iENT_DbSqliteDefaultCb(result.fields, result.rows, (long long)result.rowCount, result.columnCount, userData);
        }
    }

END_OF_ROUTINE:
    iENT_DbSqliteFreeResult(&result);
    return sts;
}

static MSG_ID_T iENT_DbSqliteBindParam(sqlite3_stmt* stmt, int index, const ENT_DB_PARAM* param)
{
    int rc;

    if(param == NULL)
    {
        IENT_LOG_ERROR("sqlite parameter is null.\n");
        return ENT_DBS_BAD_PARAMS;
    }

    switch(param->type)
    {
        case ENT_DB_PARAM_TEXT_E:
            rc = sqlite3_bind_text(stmt, index, param->value.text, -1, SQLITE_TRANSIENT);
            break;
        case ENT_DB_PARAM_INT_E:
            rc = sqlite3_bind_int(stmt, index, param->value.i32);
            break;
        case ENT_DB_PARAM_INT64_E:
            rc = sqlite3_bind_int64(stmt, index, (sqlite3_int64)param->value.i64);
            break;
        case ENT_DB_PARAM_DOUBLE_E:
            rc = sqlite3_bind_double(stmt, index, param->value.d64);
            break;
        case ENT_DB_PARAM_NULL_E:
            rc = sqlite3_bind_null(stmt, index);
            break;
        case ENT_DB_PARAM_BLOB_E:
            if(param->value.blob.size > (size_t)INT_MAX)
            {
                IENT_LOG_ERROR("sqlite blob parameter is too large.\n");
                return ENT_DBS_BAD_PARAMS;
            }
            rc = sqlite3_bind_blob(stmt,
                                   index,
                                   iENT_DbBlobData(param),
                                   (int)param->value.blob.size,
                                   SQLITE_TRANSIENT);
            break;
        default:
            IENT_LOG_ERROR("sqlite parameter type is invalid.[%d]\n", param->type);
            return ENT_DBS_BAD_PARAMS;
    }

    if(rc != SQLITE_OK)
    {
        IENT_LOG_ERROR("sqlite bind failed:[%d]\n", rc);
        return ENT_DBS_BIND_FAILED;
    }

    return ENT_SYS_NORMAL;
}

static MSG_ID_T iENT_DbSqliteBindParams(sqlite3_stmt* stmt,
                                        const ENT_DB_PARAM* params,
                                        size_t paramCount)
{
    int expectedCount;
    size_t i;
    MSG_ID_T sts;

    expectedCount = sqlite3_bind_parameter_count(stmt);
    if(expectedCount < 0)
    {
        IENT_LOG_ERROR("sqlite parameter count failed.\n");
        return ENT_DBS_RESULT_FAILED;
    }

    if((size_t)expectedCount != paramCount)
    {
        IENT_LOG_ERROR("sqlite parameter count mismatch: expected[%d] got[%zu]\n",
                       expectedCount,
                       paramCount);
        return ENT_DBS_PARAM_COUNT;
    }

    if(paramCount > 0 && params == NULL)
    {
        IENT_LOG_ERROR("sqlite parameter array is null.\n");
        return ENT_DBS_BAD_PARAMS;
    }

    for(i = 0; i < paramCount; i++)
    {
        sts = iENT_DbSqliteBindParam(stmt, (int)i + 1, &params[i]);
        if(sts < 0)
        {
            return sts;
        }
    }

    return ENT_SYS_NORMAL;
}

static MSG_ID_T iENT_DbSqliteExecWrite(sqlite3* dbHandle,
                                       sqlite3_stmt* stmt,
                                       SqlResultCB userCb,
                                       void* userData)
{
    int rc;
    int totalBefore = sqlite3_total_changes(dbHandle);
    long long rows;

    do
    {
        rc = sqlite3_step(stmt);
    }
    while(rc == SQLITE_ROW);

    if(rc != SQLITE_DONE)
    {
        IENT_LOG_ERROR("sqlite write step failed:[%d]->[%s]\n", rc, sqlite3_errmsg(dbHandle));
        return ENT_DBS_EXEC_FAILED;
    }

    /* Like the raw write completion callback, do not reuse the direct
     * DML count left by a previous statement for DDL/transaction control. */
    rows = (sqlite3_total_changes(dbHandle) == totalBefore)
         ? 0 : (long long)sqlite3_changes(dbHandle);
    if(userCb != NULL)
    {
        userCb(NULL, NULL, rows, 0, userData);
    }
    else
    {
        iENT_DbSqliteDefaultCb(NULL, NULL, rows, 0, userData);
    }

    return ENT_SYS_NORMAL;
}

/* Inspect only the suffix after SQLite's first prepared statement. Do not
 * prepare it again: the parameterized contract permits just one statement. */
static bool iENT_DbSqliteTailEmpty(const char* tail)
{
    if(tail == NULL) return false;

    while(*tail != '\0')
    {
        if(*tail == ' ' || *tail == '\t' || *tail == '\n' || *tail == '\r' ||
           *tail == '\f' || *tail == ';')
        {
            tail++;
            continue;
        }
        if(tail[0] == '-' && tail[1] == '-')
        {
            tail += 2;
            while(*tail != '\0' && *tail != '\n') tail++;
            continue;
        }
        if(tail[0] == '/' && tail[1] == '*')
        {
            const char* end = strstr(tail + 2, "*/");
            /* SQLite comments also extend to the end of input. */
            if(end == NULL) return true;
            tail = end + 2;
            continue;
        }
        return false;
    }
    return true;
}

static MSG_ID_T iENT_DbSqliteExecPrepared(sqlite3* dbHandle,
                                           const char* sql,
                                           const ENT_DB_PARAM* params,
                                           size_t paramCount,
                                           SqlResultCB userCb,
                                           void* userData,
                                           bool isWrite)
{
    MSG_ID_T sts = ENT_SYS_NORMAL;
    sqlite3_stmt* stmt = NULL;
    const char* tail = NULL;
    int rc;

    rc = sqlite3_prepare_v2(dbHandle, sql, -1, &stmt, &tail);
    if(rc != SQLITE_OK)
    {
        IENT_LOG_ERROR("sqlite prepare failed:[%d]->[%s]\n", rc, sqlite3_errmsg(dbHandle));
        sts = ENT_DBS_PREPARE_FAILED;
        goto END_OF_ROUTINE;
    }
    if(stmt == NULL || !iENT_DbSqliteTailEmpty(tail))
    {
        IENT_LOG_ERROR("sqlite parameterized calls require one statement.\n");
        sts = ENT_DBS_PREPARE_FAILED;
        goto END_OF_ROUTINE;
    }

    sts = iENT_DbSqliteBindParams(stmt, params, paramCount);
    if(sts < 0)
    {
        goto END_OF_ROUTINE;
    }

    if(isWrite || sqlite3_column_count(stmt) == 0)
    {
        sts = iENT_DbSqliteExecWrite(dbHandle, stmt, userCb, userData);
        goto END_OF_ROUTINE;
    }

    sts = iENT_DbSqliteCollectRows(dbHandle, stmt, userCb, userData);

END_OF_ROUTINE:
    rc = sqlite3_finalize(stmt);
    if(sts >= 0 && rc != SQLITE_OK)
    {
        IENT_LOG_ERROR("sqlite statement finalize failed:[%d]->[%s]\n", rc, sqlite3_errmsg(dbHandle));
        sts = ENT_DBS_EXEC_FAILED;
    }
    return sts;
}

MSG_ID_T ENT_DbSqliteReadParams(sqlite3* dbHandle,
                                const char* sql,
                                const ENT_DB_PARAM* params,
                                size_t paramCount,
                                SqlResultCB userCb,
                                void* userData)
{
    if(dbHandle == NULL || sql == NULL || (userCb != NULL && userData == NULL))
    {
        IENT_LOG_ERROR("Arguments are invalid.\n");
        return ENT_DBS_BAD_ARGUMENT;
    }

    return iENT_DbSqliteExecPrepared(dbHandle, sql, params, paramCount, userCb, userData, false);
}

MSG_ID_T ENT_DbSqliteWriteParams(sqlite3* dbHandle,
                                 const char* sql,
                                 const ENT_DB_PARAM* params,
                                 size_t paramCount,
                                 SqlResultCB userCb,
                                 void* userData)
{
    if(dbHandle == NULL || sql == NULL || (userCb != NULL && userData == NULL))
    {
        IENT_LOG_ERROR("Arguments are invalid.\n");
        return ENT_DBS_BAD_ARGUMENT;
    }

    return iENT_DbSqliteExecPrepared(dbHandle, sql, params, paramCount, userCb, userData, true);
}

static MSG_ID_T iENT_DbSqliteReadCb(void *data, int argc, char **argv, char **azColName)
{
    USER_SQLITE_READ* userCtx = (USER_SQLITE_READ*)data;
    if(data == NULL)
    {
        return ENT_DBS_BAD_ARGUMENT;
    }
    if(userCtx->userCb != NULL)
    {
        userCtx->userCb(azColName, argv, 1, argc, userCtx->userData);
    }
    else
    {
        iENT_DbSqliteDefaultCb(azColName, argv, 1, argc, userCtx->userData);
    }
    return ENT_SYS_NORMAL;
}

static MSG_ID_T iENT_DbSqliteWriteCb(void *data, int argc, char **argv, char **azColName)
{
    USER_SQLITE_WRITE* userCtx = (USER_SQLITE_WRITE*)data;
    if(data == NULL)
    {
        return ENT_DBS_BAD_ARGUMENT;
    }

    userCtx->rowCallbacks++;
    if(userCtx->userCb != NULL)
    {
        userCtx->userCb(azColName, argv, 1, argc, userCtx->userData);
    }
    else
    {
        iENT_DbSqliteDefaultCb(azColName, argv, 1, argc, userCtx->userData);
    }
    return ENT_SYS_NORMAL;
}

MSG_ID_T ENT_DbSqliteRead(sqlite3* dbHandle,const char* query,SqlResultCB userCb,void* userData)
{
    int rc;
    char* errMsg = NULL;
    USER_SQLITE_READ sqliteUser;

    if(dbHandle == NULL || query == NULL || (userCb != NULL && userData == NULL))
    {
        IENT_LOG_ERROR("Arguments are invalid.\n");
        return ENT_DBS_BAD_ARGUMENT;
    }
    sqliteUser.userCb = userCb;
    sqliteUser.userData = userData;
    rc = sqlite3_exec(dbHandle, query, iENT_DbSqliteReadCb, &sqliteUser, &errMsg);
    if(rc != SQLITE_OK)
    {
        IENT_LOG_ERROR("Can't read table :[%d]->[%s]\n", rc, errMsg);
        sqlite3_free(errMsg);
        return ENT_DBS_QUERY_FAILED;
    }

    return ENT_SYS_NORMAL;
}

MSG_ID_T ENT_DbSqliteWrite(sqlite3* dbHandle,const char* query,SqlResultCB userCb,void* userData)
{
    MSG_ID_T sts = ENT_SYS_NORMAL;
    int rc;
    int totalBefore;
    char* errMsg = NULL;
    USER_SQLITE_WRITE sqliteUser;

    if(dbHandle == NULL || query == NULL || (userCb != NULL && userData == NULL))
    {
        IENT_LOG_ERROR("Arguments are invalid.\n");
        return ENT_DBS_BAD_ARGUMENT;
    }

    sqliteUser.userCb = userCb;
    sqliteUser.userData = userData;
    sqliteUser.rowCallbacks = 0;

    totalBefore = sqlite3_total_changes(dbHandle);
    rc = sqlite3_exec(dbHandle, query, iENT_DbSqliteWriteCb, &sqliteUser, &errMsg);
    if(rc != SQLITE_OK)
    {
        IENT_LOG_ERROR("Can't exec sql [%s] :[%d]->[%s]\n", query, rc, errMsg);
        sqlite3_free(errMsg);
        sts = ENT_DBS_QUERY_FAILED;
    }
    else if(userCb != NULL && sqliteUser.rowCallbacks == 0)
    {
        /* sqlite3_exec does not invoke row callbacks for ordinary DML.
         * Match the parameterized write API's completion contract.
         * Do not double-notify queries with a RETURNING result set. */
        /* DDL does not change sqlite3_changes(): avoid reporting the row
         * count left over from a previous unrelated DML statement. */
        long long affected = (sqlite3_total_changes(dbHandle) == totalBefore)
                           ? 0 : (long long)sqlite3_changes(dbHandle);
        userCb(NULL, NULL, affected, 0, userData);
    }
    return sts;
}
#endif

#if ENT_ENABLE_SQLITE && ENT_SQLITE_FOUND
static int iENT_DbSqliteExecPragma(sqlite3* dbHandle, const char* sql)
{
    char* errMsg = NULL;
    int rc = sqlite3_exec(dbHandle, sql, NULL, NULL, &errMsg);

    if(rc != SQLITE_OK)
    {
        IENT_LOG_ERROR("Can't apply sqlite pragma [%s] :[%d]->[%s]\n",
                       sql, rc, errMsg != NULL ? errMsg : "unknown");
        sqlite3_free(errMsg);
        return ENT_DBS_EXEC_FAILED;
    }
    return ENT_SYS_NORMAL;
}

static int iENT_DbSqliteApplyJournalMode(sqlite3* dbHandle, const char* name)
{
    char sql[64];
    sqlite3_stmt* stmt = NULL;
    const unsigned char* actual = NULL;
    int rc;

    if(snprintf(sql, sizeof(sql), "PRAGMA journal_mode=%s;", name) >= (int)sizeof(sql))
    {
        return ENT_DBS_BAD_PARAMS;
    }
    rc = sqlite3_prepare_v2(dbHandle, sql, -1, &stmt, NULL);
    if(rc != SQLITE_OK)
    {
        IENT_LOG_ERROR("Can't prepare sqlite journal mode [%s] :[%d]->[%s]\n",
                       name, rc, sqlite3_errmsg(dbHandle));
        return ENT_DBS_EXEC_FAILED;
    }
    rc = sqlite3_step(stmt);
    if(rc == SQLITE_ROW)
    {
        actual = sqlite3_column_text(stmt, 0);
    }
    if(rc != SQLITE_ROW || actual == NULL ||
       strcmp((const char*)actual, name) != 0)
    {
        IENT_LOG_ERROR("SQLite journal mode [%s] was not applied (actual [%s]).\n",
                       name, actual != NULL ? (const char*)actual : "none");
        sqlite3_finalize(stmt);
        return ENT_DBS_EXEC_FAILED;
    }
    rc = sqlite3_finalize(stmt);
    if(rc != SQLITE_OK)
    {
        IENT_LOG_ERROR("sqlite journal mode finalize failed:[%d]->[%s]\n",
                       rc, sqlite3_errmsg(dbHandle));
        return ENT_DBS_EXEC_FAILED;
    }
    return ENT_SYS_NORMAL;
}

MSG_ID_T iENT_DbSqliteSet(DB_CFG* dbCfg, const ENT_DB_SQLITE_OPTIONS* options)
{
    static const char* journalNames[] =
    {
        "delete", "truncate", "persist", "memory", "wal", "off"
    };
    char sql[96];
    sqlite3* dbHandle;
    MSG_ID_T sts = ENT_SYS_NORMAL;
    unsigned int fields;

    if(dbCfg == NULL || options == NULL)
    {
        return ENT_DBS_BAD_ARGUMENT;
    }
    if(options->structSize != sizeof(*options))
    {
        return ENT_DBS_BAD_PARAMS;
    }
    fields = options->fields;
    if((fields & ~ENT_DB_SQLITE_OPT_ALL) != 0 ||
       ((fields & ENT_DB_SQLITE_OPT_BUSY_TIMEOUT) && options->busyTimeoutMs < 0) ||
       ((fields & ENT_DB_SQLITE_OPT_CACHE_SIZE) && options->cacheSizeKib == 0) ||
       ((fields & ENT_DB_SQLITE_OPT_FOREIGN_KEYS) &&
        options->foreignKeys != 0 && options->foreignKeys != 1) ||
       ((fields & ENT_DB_SQLITE_OPT_TEMP_STORE) &&
        (options->tempStore < ENT_DB_SQLITE_TEMP_DEFAULT_E ||
         options->tempStore > ENT_DB_SQLITE_TEMP_MEMORY_E)) ||
       ((fields & ENT_DB_SQLITE_OPT_SYNCHRONOUS) &&
        (options->synchronous < ENT_DB_SQLITE_SYNC_OFF_E ||
         options->synchronous > ENT_DB_SQLITE_SYNC_EXTRA_E)) ||
       ((fields & ENT_DB_SQLITE_OPT_JOURNAL_MODE) &&
        (options->journalMode < ENT_DB_SQLITE_JOURNAL_DELETE_E ||
         options->journalMode > ENT_DB_SQLITE_JOURNAL_OFF_E)))
    {
        return ENT_DBS_BAD_PARAMS;
    }
    if(dbCfg->dbType != SQLITE_TYPE || dbCfg->dbInstance.sqlite == NULL)
    {
        return ENT_DBS_UNSUPPORTED;
    }
    dbHandle = dbCfg->dbInstance.sqlite;

    if(fields & ENT_DB_SQLITE_OPT_BUSY_TIMEOUT)
    {
        int rc;
#ifdef ENT_DB_TEST_HOOKS
        if(sDbSqliteTestFailNextBusyTimeout)
        {
            sDbSqliteTestFailNextBusyTimeout = 0;
            rc = SQLITE_ERROR;
        }
        else
#endif
        {
            rc = sqlite3_busy_timeout(dbHandle, options->busyTimeoutMs);
        }
        if(rc != SQLITE_OK)
        {
            IENT_LOG_ERROR("sqlite busy_timeout failed:[%d]\n", rc);
            return ENT_DBS_EXEC_FAILED;
        }
    }
    if(fields & ENT_DB_SQLITE_OPT_FOREIGN_KEYS)
    {
        snprintf(sql, sizeof(sql), "PRAGMA foreign_keys=%d;", options->foreignKeys);
        if((sts = iENT_DbSqliteExecPragma(dbHandle, sql)) != ENT_SYS_NORMAL) return sts;
    }
    if(fields & ENT_DB_SQLITE_OPT_TEMP_STORE)
    {
        snprintf(sql, sizeof(sql), "PRAGMA temp_store=%d;", options->tempStore);
        if((sts = iENT_DbSqliteExecPragma(dbHandle, sql)) != ENT_SYS_NORMAL) return sts;
    }
    if(fields & ENT_DB_SQLITE_OPT_SYNCHRONOUS)
    {
        snprintf(sql, sizeof(sql), "PRAGMA synchronous=%d;", options->synchronous);
        if((sts = iENT_DbSqliteExecPragma(dbHandle, sql)) != ENT_SYS_NORMAL) return sts;
    }
    if(fields & ENT_DB_SQLITE_OPT_CACHE_SIZE)
    {
        int cacheSizeKib = options->cacheSizeKib;
        if(cacheSizeKib > 0)
        {
            cacheSizeKib = -cacheSizeKib;
        }
        snprintf(sql, sizeof(sql), "PRAGMA cache_size=%d;", cacheSizeKib);
        if((sts = iENT_DbSqliteExecPragma(dbHandle, sql)) != ENT_SYS_NORMAL) return sts;
    }
    if(fields & ENT_DB_SQLITE_OPT_JOURNAL_MODE)
    {
        return iENT_DbSqliteApplyJournalMode(dbHandle, journalNames[options->journalMode]);
    }
    return sts;
}
#endif

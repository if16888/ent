#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

#include "ient_comm.h"
#include "ient_runtime.h"
#include "ient_db.h"
#include "ent_db.h"
#include "ent_msg.h"

MSG_ID_T iENT_DbReInit(DB_HANDLE dbHandle,
                       DB_TYPE dbType,
                       const char* host,
                       const char* database,
                       const char* user,
                       const char* passwd,
                       int port);

ENT_CTX gEntCtx;

typedef struct DB_READ_CAPTURE {
    int called;
    long long row_num;
    int column_num;
    char name[32];
} DB_READ_CAPTURE;

typedef struct TEST_EVENT {
#ifdef _WIN32
    CRITICAL_SECTION lock;
    CONDITION_VARIABLE cv;
#else
    pthread_mutex_t lock;
    pthread_cond_t cv;
#endif
    int signaled;
} TEST_EVENT;

typedef struct DB_CLOSE_WAIT_PROBE {
    TEST_EVENT callback_entered;
    TEST_EVENT callback_release;
    TEST_EVENT close_started;
    volatile int callback_calls;
    volatile int close_finished;
} DB_CLOSE_WAIT_PROBE;

typedef struct DB_READ_THREAD_CTX {
    DB_HANDLE db_handle;
    DB_CLOSE_WAIT_PROBE* probe;
    MSG_ID_T status;
} DB_READ_THREAD_CTX;

typedef struct DB_CLOSE_THREAD_CTX {
    DB_HANDLE db_handle;
    DB_CLOSE_WAIT_PROBE* probe;
    MSG_ID_T status;
} DB_CLOSE_THREAD_CTX;

static int expect_true(int condition, const char* message)
{
    if(!condition)
    {
        fprintf(stderr, "%s\n", message);
        return 1;
    }

    return 0;
}

MSG_ID_T ENT_LogInit(void)
{
    return 0;
}

MSG_ID_T ENT_LogClose(void)
{
    return 0;
}

MSG_ID_T ENT_LogInitHandle(ENT_LOG* pLogHandle, const char* moduleName, const char* logPath)
{
    (void)pLogHandle;
    (void)moduleName;
    (void)logPath;
    return 0;
}

MSG_ID_T ENT_LogSetOption(ENT_LOG logHandle, ENT_LOG_OPTIONS_E option, const void* arg)
{
    (void)logHandle;
    (void)option;
    (void)arg;
    return 0;
}

MSG_ID_T ENT_LogCloseHandle(ENT_LOG logHandle)
{
    (void)logHandle;
    return 0;
}

MSG_ID_T ENT_LogRaw(ENT_LOG logHandle, const char* format, ...)
{
    (void)logHandle;
    (void)format;
    return 0;
}

MSG_ID_T ENT_LogFatal(ENT_LOG logHandle, const char* format, ...)
{
    (void)logHandle;
    (void)format;
    return 0;
}

MSG_ID_T ENT_LogError(ENT_LOG logHandle, const char* format, ...)
{
    (void)logHandle;
    (void)format;
    return 0;
}

MSG_ID_T ENT_LogWarn(ENT_LOG logHandle, const char* format, ...)
{
    (void)logHandle;
    (void)format;
    return 0;
}

MSG_ID_T ENT_LogPrint(ENT_LOG logHandle, const char* format, ...)
{
    (void)logHandle;
    (void)format;
    return 0;
}

MSG_ID_T ENT_LogDebug(ENT_LOG logHandle, const char* format, ...)
{
    (void)logHandle;
    (void)format;
    return 0;
}

static void test_sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000U);
#endif
}

static int test_event_init(TEST_EVENT* ev)
{
    if(ev == NULL)
    {
        return 1;
    }
#ifdef _WIN32
    InitializeCriticalSection(&ev->lock);
    InitializeConditionVariable(&ev->cv);
#else
    if(pthread_mutex_init(&ev->lock, NULL) != 0)
    {
        return 1;
    }
    if(pthread_cond_init(&ev->cv, NULL) != 0)
    {
        pthread_mutex_destroy(&ev->lock);
        return 1;
    }
#endif
    ev->signaled = 0;
    return 0;
}

static void test_event_destroy(TEST_EVENT* ev)
{
    if(ev == NULL)
    {
        return;
    }
#ifdef _WIN32
    DeleteCriticalSection(&ev->lock);
#else
    pthread_cond_destroy(&ev->cv);
    pthread_mutex_destroy(&ev->lock);
#endif
    ev->signaled = 0;
}

static void test_event_signal(TEST_EVENT* ev)
{
    if(ev == NULL)
    {
        return;
    }
#ifdef _WIN32
    EnterCriticalSection(&ev->lock);
    ev->signaled = 1;
    WakeAllConditionVariable(&ev->cv);
    LeaveCriticalSection(&ev->lock);
#else
    pthread_mutex_lock(&ev->lock);
    ev->signaled = 1;
    pthread_cond_broadcast(&ev->cv);
    pthread_mutex_unlock(&ev->lock);
#endif
}

static void test_event_wait(TEST_EVENT* ev)
{
    if(ev == NULL)
    {
        return;
    }
#ifdef _WIN32
    EnterCriticalSection(&ev->lock);
    while(!ev->signaled)
    {
        SleepConditionVariableCS(&ev->cv, &ev->lock, INFINITE);
    }
    LeaveCriticalSection(&ev->lock);
#else
    pthread_mutex_lock(&ev->lock);
    while(!ev->signaled)
    {
        pthread_cond_wait(&ev->cv, &ev->lock);
    }
    pthread_mutex_unlock(&ev->lock);
#endif
}

static int prepare_temp_db_path(char* db_path, size_t db_path_len)
{
#ifdef _WIN32
    char temp_dir[MAX_PATH];
    char temp_file[MAX_PATH];

    if(GetTempPathA((DWORD)sizeof(temp_dir), temp_dir) == 0)
    {
        fprintf(stderr, "GetTempPathA failed\n");
        return 1;
    }

    if(GetTempFileNameA(temp_dir, "edb", 0, temp_file) == 0)
    {
        fprintf(stderr, "GetTempFileNameA failed\n");
        return 1;
    }

    DeleteFileA(temp_file);

    if(snprintf(db_path, db_path_len, "%s.sqlite", temp_file) >= (int)db_path_len)
    {
        fprintf(stderr, "temporary SQLite path is too long\n");
        return 1;
    }

    DeleteFileA(db_path);
    return 0;
#else
    char db_template[] = "/tmp/ent_db_test_XXXXXX";
    int fd = mkstemp(db_template);

    if(fd < 0)
    {
        perror("mkstemp");
        return 1;
    }

    close(fd);
    unlink(db_template);

    if(snprintf(db_path, db_path_len, "%s.sqlite", db_template) >= (int)db_path_len)
    {
        fprintf(stderr, "temporary SQLite path is too long\n");
        return 1;
    }

    unlink(db_path);
    return 0;
#endif
}

static void cleanup_temp_db_path(const char* db_path)
{
    char sidecar[600];

#ifdef _WIN32
    DeleteFileA(db_path);
    snprintf(sidecar, sizeof(sidecar), "%s-wal", db_path);
    DeleteFileA(sidecar);
    snprintf(sidecar, sizeof(sidecar), "%s-shm", db_path);
    DeleteFileA(sidecar);
#else
    unlink(db_path);
    snprintf(sidecar, sizeof(sidecar), "%s-wal", db_path);
    unlink(sidecar);
    snprintf(sidecar, sizeof(sidecar), "%s-shm", db_path);
    unlink(sidecar);
#endif
}

static void capture_single_name_row(char** fields, char** row_res, long long row_num, int column_num, void* user_data)
{
    DB_READ_CAPTURE* capture = (DB_READ_CAPTURE*)user_data;
    int column_idx = 0;

    if(capture == NULL)
    {
        return;
    }

    capture->called++;
    capture->row_num = row_num;
    capture->column_num = column_num;

    for(column_idx = 0; column_idx < column_num; ++column_idx)
    {
        if(fields[column_idx] != NULL && strcmp(fields[column_idx], "name") == 0 && row_res[column_idx] != NULL)
        {
            snprintf(capture->name, sizeof(capture->name), "%s", row_res[column_idx]);
        }
    }
}

static void blocking_read_callback(char** fields, char** row_res, long long row_num, int column_num, void* user_data)
{
    DB_CLOSE_WAIT_PROBE* probe = (DB_CLOSE_WAIT_PROBE*)user_data;
    (void)fields;
    (void)row_res;
    (void)row_num;
    (void)column_num;
    if(probe == NULL)
    {
        return;
    }
    probe->callback_calls++;
    test_event_signal(&probe->callback_entered);
    test_event_wait(&probe->callback_release);
}

#ifdef _WIN32
static DWORD WINAPI db_read_thread_proc(LPVOID data)
#else
static void* db_read_thread_proc(void* data)
#endif
{
    DB_READ_THREAD_CTX* ctx = (DB_READ_THREAD_CTX*)data;
    ctx->status = ENT_DbRead(ctx->db_handle,
                             "SELECT name FROM test_user WHERE id = 1;",
                             blocking_read_callback,
                             ctx->probe);
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

#ifdef _WIN32
static DWORD WINAPI db_close_thread_proc(LPVOID data)
#else
static void* db_close_thread_proc(void* data)
#endif
{
    DB_CLOSE_THREAD_CTX* ctx = (DB_CLOSE_THREAD_CTX*)data;
    test_event_signal(&ctx->probe->close_started);
    ctx->status = ENT_DbCloseHandle(&ctx->db_handle);
    ctx->probe->close_finished = 1;
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static int reset_db_service(void)
{
    ENT_DbClose();
    return ENT_DbInit();
}

static int read_env_or_null(const char* name, char* out, size_t out_len)
{
    char* value = ENT_GetEnvDup(name);

    if(out == NULL || out_len == 0)
    {
        free(value);
        return 0;
    }

    if(value == NULL)
    {
        out[0] = '\0';
        return 0;
    }

    if(strlen(value) + 1 > out_len)
    {
        free(value);
        out[0] = '\0';
        return 0;
    }

    memcpy(out, value, strlen(value) + 1);
    free(value);
    return (out[0] != '\0');
}

static int read_env_or_default_int(const char* name, int fallback)
{
    char* value = ENT_GetEnvDup(name);
    int result = fallback;

    if(value == NULL)
    {
        return fallback;
    }

    result = atoi(value);
    free(value);
    return result;
}

static int test_db_init_handle_rejects_uninitialized_service(void)
{
    DB_HANDLE db_handle = NULL;

    ENT_DbClose();

    return expect_true(ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, "ignored.db", NULL, NULL, 0) == ENT_DBS_NOT_INITIALIZED,
                       "ENT_DbInitHandle should reject calls before ENT_DbInit");
}

static int test_db_init_handle_rejects_nonnull_without_dereference(void)
{
    DB_HANDLE untrusted = (DB_HANDLE)(uintptr_t)1;
    MSG_ID_T status = ENT_DbInitHandle(&untrusted, SQLITE_TYPE, NULL, "ignored.db", NULL, NULL, 0);
    if(expect_true(status == ENT_DBS_IN_USE,
                   "DB init must reject a non-NULL output without dereferencing it") != 0)
    {
        return 1;
    }
    return expect_true(untrusted == (DB_HANDLE)(uintptr_t)1,
                       "DB init must preserve the rejected output slot");
}

static int test_db_api_rejects_null_handles(void)
{
    MSG_ID_T init_sts = 0;

    init_sts = reset_db_service();
    if(expect_true(init_sts == ENT_SYS_NORMAL || init_sts == ENT_SYS_ALREADY_INITIALIZED,
                   "ENT_DbInit should initialize the DB service before NULL-handle validation") != 0)
    {
        return 1;
    }

    if(expect_true(ENT_DbOpen(NULL) == ENT_DBS_BAD_ARGUMENT,
                   "ENT_DbOpen should reject NULL handles") != 0)
    {
        ENT_DbClose();
        return 1;
    }

    if(expect_true(ENT_DbRead(NULL, "SELECT 1;", NULL, NULL) == ENT_DBS_BAD_ARGUMENT,
                   "ENT_DbRead should reject NULL handles") != 0)
    {
        ENT_DbClose();
        return 1;
    }

    if(expect_true(ENT_DbWrite(NULL, "SELECT 1;", NULL, NULL) == ENT_DBS_BAD_ARGUMENT,
                   "ENT_DbWrite should reject NULL handles") != 0)
    {
        ENT_DbClose();
        return 1;
    }

    return expect_true(ENT_DbClose() == 0,
                       "ENT_DbClose should close the DB service after NULL-handle validation");
}

static int test_db_close_rejects_live_handles(void)
{
    char db_path[512];
    DB_HANDLE db_handle = NULL;
    MSG_ID_T init_sts = 0;

    memset(db_path, 0, sizeof(db_path));
    if(prepare_temp_db_path(db_path, sizeof(db_path)) != 0)
    {
        return 1;
    }

    init_sts = reset_db_service();
    if(expect_true(init_sts == ENT_SYS_NORMAL || init_sts == ENT_SYS_ALREADY_INITIALIZED,
                   "ENT_DbInit should initialize the DB service before live-handle close validation") != 0)
    {
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) == 0,
                   "ENT_DbInitHandle should create a SQLite handle for live-handle close validation") != 0)
    {
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(ENT_DbClose() == ENT_DBS_IN_USE,
                   "ENT_DbClose should refuse to tear down the DB service while handles are still live") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(ENT_DbCloseHandle(&db_handle) == 0,
                   "ENT_DbCloseHandle should close the live SQLite handle after service-close rejection") != 0)
    {
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    cleanup_temp_db_path(db_path);
    return expect_true(ENT_DbClose() == 0,
                       "ENT_DbClose should succeed after all live handles are closed");
}

static int test_db_handle_lock_cycles(void)
{
    unsigned int index;
    MSG_ID_T init_sts = reset_db_service();

    if(expect_true(init_sts == ENT_SYS_NORMAL || init_sts == ENT_SYS_ALREADY_INITIALIZED,
                   "ENT_DbInit should initialize the DB service before lock cycling") != 0)
    {
        return 1;
    }

    for(index = 0; index < 64; ++index)
    {
        DB_HANDLE db_handle = NULL;
        if(expect_true(ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, NULL, NULL, NULL, 0) == 0,
                       "ENT_DbInitHandle should allocate a fresh UTL lock each cycle") != 0)
        {
            ENT_DbClose();
            return 1;
        }
        if(expect_true(ENT_DbCloseHandle(&db_handle) == 0,
                       "ENT_DbCloseHandle should release the per-handle UTL lock") != 0)
        {
            ENT_DbClose();
            return 1;
        }
    }

    return expect_true(ENT_DbClose() == 0,
                       "ENT_DbClose should succeed after lock cycling");
}

static int test_sqlite_close_busy_preserves_handle_for_retry(void)
{
#if !ENT_ENABLE_SQLITE || !ENT_SQLITE_FOUND
    return 0;
#else
    char db_path[512];
    DB_HANDLE db_handle = NULL;
    DB_CFG* db_cfg = NULL;
    sqlite3_stmt* stmt = NULL;
    MSG_ID_T sts;
    int rc = 1;

    memset(db_path, 0, sizeof(db_path));
    if(prepare_temp_db_path(db_path, sizeof(db_path)) != 0)
    {
        return 1;
    }
    if(reset_db_service() != ENT_SYS_NORMAL ||
       ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) != ENT_SYS_NORMAL ||
       ENT_DbOpen(db_handle) != ENT_SYS_NORMAL)
    {
        goto END_OF_ROUTINE;
    }

    db_cfg = (DB_CFG*)db_handle;
    if(sqlite3_prepare_v2(db_cfg->dbInstance.sqlite, "SELECT 1;", -1, &stmt, NULL) != SQLITE_OK)
    {
        goto END_OF_ROUTINE;
    }

    sts = ENT_DbCloseHandle(&db_handle);
    if(expect_true(sts == ENT_DBS_IN_USE,
                   "ENT_DbCloseHandle should report busy when sqlite has an unfinalized statement") != 0 ||
       expect_true(db_handle != NULL,
                   "ENT_DbCloseHandle should preserve the handle after a retryable close failure") != 0 ||
       expect_true(db_cfg->handleState == ENT_DB_HANDLE_ACTIVE_E && db_cfg->isInit,
                   "ENT_DbCloseHandle should restore active state after a retryable close failure") != 0)
    {
        goto END_OF_ROUTINE;
    }

    if(expect_true(ENT_DbOpen(db_handle) == ENT_SYS_NORMAL,
                   "a handle restored after retryable close failure should remain usable") != 0)
    {
        goto END_OF_ROUTINE;
    }

    sqlite3_finalize(stmt);
    stmt = NULL;
    if(expect_true(ENT_DbCloseHandle(&db_handle) == ENT_SYS_NORMAL,
                   "ENT_DbCloseHandle should succeed after the sqlite statement is finalized") != 0 ||
       expect_true(db_handle == NULL,
                   "ENT_DbCloseHandle should clear the handle after retry succeeds") != 0)
    {
        goto END_OF_ROUTINE;
    }
    rc = 0;

END_OF_ROUTINE:
    if(stmt != NULL)
    {
        sqlite3_finalize(stmt);
    }
    if(db_handle != NULL)
    {
        ENT_DbCloseHandle(&db_handle);
    }
    ENT_DbClose();
    cleanup_temp_db_path(db_path);
    return rc;
#endif
}

static int test_db_close_rollback_failure_preserves_transaction(void)
{
#if !ENT_ENABLE_SQLITE || !ENT_SQLITE_FOUND
    return 0;
#else
    char db_path[512];
    DB_HANDLE db_handle = NULL;
    DB_CFG* db_cfg = NULL;
    sqlite3_stmt* stmt = NULL;
    MSG_ID_T sts;
    int rc = 1;

    memset(db_path, 0, sizeof(db_path));
    if(prepare_temp_db_path(db_path, sizeof(db_path)) != 0)
    {
        return 1;
    }
    if(reset_db_service() != ENT_SYS_NORMAL ||
       ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) != ENT_SYS_NORMAL ||
       ENT_DbOpen(db_handle) != ENT_SYS_NORMAL ||
       ENT_DbBegin(db_handle, ENT_DB_TXN_IMMEDIATE_E) != ENT_SYS_NORMAL)
    {
        goto END_OF_ROUTINE;
    }

    db_cfg = (DB_CFG*)db_handle;
    if(sqlite3_prepare_v2(db_cfg->dbInstance.sqlite, "SELECT 1;", -1, &stmt, NULL) != SQLITE_OK)
    {
        goto END_OF_ROUTINE;
    }

    iENT_DbTestFailNextRollback();
    sts = ENT_DbCloseHandle(&db_handle);
    if(expect_true(sts == ENT_DBS_IN_USE,
                   "rollback failure with an open statement should make close retryable") != 0 ||
       expect_true(db_handle != NULL,
                   "a retryable close failure must preserve the handle") != 0 ||
       expect_true(db_cfg->handleState == ENT_DB_HANDLE_ACTIVE_E && db_cfg->isInit &&
                   db_cfg->txnActive == 1,
                   "a failed rollback must keep txnActive until the caller retries") != 0)
    {
        goto END_OF_ROUTINE;
    }

    if(expect_true(ENT_DbCloseHandle(&db_handle) == ENT_DBS_IN_USE,
                   "the still-open statement should keep blocking close") != 0 ||
       expect_true(db_cfg->txnActive == 0,
                   "a successful rollback retry should clear txnActive") != 0)
    {
        goto END_OF_ROUTINE;
    }

    sqlite3_finalize(stmt);
    stmt = NULL;
    if(expect_true(ENT_DbCloseHandle(&db_handle) == ENT_SYS_NORMAL,
                   "close should succeed after rollback and statement cleanup") != 0 ||
       expect_true(db_handle == NULL,
                   "successful close should clear the handle") != 0)
    {
        goto END_OF_ROUTINE;
    }
    rc = 0;

END_OF_ROUTINE:
    if(stmt != NULL)
    {
        sqlite3_finalize(stmt);
    }
    if(db_handle != NULL)
    {
        ENT_DbCloseHandle(&db_handle);
    }
    ENT_DbClose();
    cleanup_temp_db_path(db_path);
    return rc;
#endif
}

static int test_db_close_sync_failure_preserves_handle(void)
{
#if !ENT_ENABLE_SQLITE || !ENT_SQLITE_FOUND
    return 0;
#else
    DB_HANDLE db_handle = NULL;
    DB_CFG* db_cfg = NULL;
    long handles_before;
    int rc = 1;

    if(reset_db_service() != ENT_SYS_NORMAL ||
       ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, ":memory:", NULL, NULL, 0) != ENT_SYS_NORMAL)
    {
        goto END_OF_ROUTINE;
    }
    db_cfg = (DB_CFG*)db_handle;
    handles_before = sDbNum;

    iENT_DbTestFailNextHandleDestroy();
    if(expect_true(ENT_DbCloseHandle(&db_handle) == ENT_DBS_IN_USE,
                   "a handle-lock close failure should be retryable") != 0 ||
       expect_true(db_handle != NULL,
                   "a handle-lock close failure must preserve the handle") != 0 ||
       expect_true(db_cfg->handleState == ENT_DB_HANDLE_ACTIVE_E && db_cfg->isInit &&
                   sDbNum == handles_before,
                   "a handle-lock close failure must restore ACTIVE state and the handle count") != 0)
    {
        goto END_OF_ROUTINE;
    }

    iENT_DbTestFailNextLifecycleDestroy();
    if(expect_true(ENT_DbCloseHandle(&db_handle) == ENT_DBS_IN_USE,
                   "a lifecycle destroy failure should be retryable") != 0 ||
       expect_true(db_handle != NULL,
                   "a lifecycle destroy failure must preserve the handle") != 0 ||
       expect_true(db_cfg->handleState == ENT_DB_HANDLE_ACTIVE_E && db_cfg->isInit &&
                   sDbNum == handles_before,
                   "a lifecycle destroy failure must restore ACTIVE state and the handle count") != 0)
    {
        goto END_OF_ROUTINE;
    }
    if(expect_true(ENT_DbOpen(db_handle) == ENT_SYS_NORMAL,
                   "a handle restored after sync cleanup failure should remain openable") != 0 ||
       expect_true(ENT_DbCloseHandle(&db_handle) == ENT_SYS_NORMAL,
                   "close should succeed after sync cleanup failures are retried") != 0 ||
       expect_true(db_handle == NULL,
                   "successful close should clear the handle") != 0 ||
       expect_true(sDbNum == handles_before - 1,
                   "successful retry should release exactly one DB handle"))
    {
        goto END_OF_ROUTINE;
    }
    rc = 0;

END_OF_ROUTINE:
    if(db_handle != NULL)
    {
        ENT_DbCloseHandle(&db_handle);
    }
    ENT_DbClose();
    return rc;
#endif
}

static int test_db_close_handle_waits_for_active_read(void)
{
    char db_path[512];
    DB_HANDLE db_handle = NULL;
    DB_CLOSE_WAIT_PROBE probe;
    DB_READ_THREAD_CTX read_ctx;
    DB_CLOSE_THREAD_CTX close_ctx;
    DB_READ_CAPTURE capture;
    ENT_DB_PARAM read_param;
    ENT_DB_PARAM write_param;
    MSG_ID_T init_sts = 0;
    int rc = 0;

    memset(db_path, 0, sizeof(db_path));
    memset(&probe, 0, sizeof(probe));
    memset(&read_ctx, 0, sizeof(read_ctx));
    memset(&close_ctx, 0, sizeof(close_ctx));
    memset(&capture, 0, sizeof(capture));
    memset(&read_param, 0, sizeof(read_param));
    memset(&write_param, 0, sizeof(write_param));
    read_param.type = ENT_DB_PARAM_INT_E;
    read_param.value.i32 = 1;
    write_param.type = ENT_DB_PARAM_TEXT_E;
    write_param.value.text = "frank";

    if(prepare_temp_db_path(db_path, sizeof(db_path)) != 0)
    {
        return 1;
    }

    if(test_event_init(&probe.callback_entered) != 0 ||
       test_event_init(&probe.callback_release) != 0 ||
       test_event_init(&probe.close_started) != 0)
    {
        test_event_destroy(&probe.callback_entered);
        test_event_destroy(&probe.callback_release);
        test_event_destroy(&probe.close_started);
        cleanup_temp_db_path(db_path);
        return 1;
    }

    init_sts = reset_db_service();
    if(expect_true(init_sts == ENT_SYS_NORMAL || init_sts == ENT_SYS_ALREADY_INITIALIZED,
                   "ENT_DbInit should initialize the DB service before concurrent close testing") != 0)
    {
        rc = 1;
        goto CLEANUP;
    }

    if(expect_true(ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) == 0,
                   "ENT_DbInitHandle should create a SQLite handle for concurrent close testing") != 0)
    {
        rc = 1;
        goto CLEANUP;
    }

    if(expect_true(ENT_DbWrite(db_handle, "CREATE TABLE test_user(id INTEGER PRIMARY KEY, name TEXT NOT NULL);", NULL, NULL) == 0,
                   "ENT_DbWrite should create a SQLite table for concurrent close testing") != 0)
    {
        rc = 1;
        goto HANDLE_CLEANUP;
    }

    if(expect_true(ENT_DbWrite(db_handle, "INSERT INTO test_user(name) VALUES('eve');", NULL, NULL) == 0,
                   "ENT_DbWrite should insert a SQLite row for concurrent close testing") != 0)
    {
        rc = 1;
        goto HANDLE_CLEANUP;
    }

    read_ctx.db_handle = db_handle;
    read_ctx.probe = &probe;
    read_ctx.status = ENT_DBS_RESULT_FAILED;

    close_ctx.db_handle = db_handle;
    close_ctx.probe = &probe;
    close_ctx.status = ENT_DBS_RESULT_FAILED;

#ifdef _WIN32
    {
        HANDLE read_thread = CreateThread(NULL, 0, db_read_thread_proc, &read_ctx, 0, NULL);
        HANDLE close_thread = NULL;
        if(expect_true(read_thread != NULL,
                       "read helper thread should start for concurrent close testing") != 0)
        {
            rc = 1;
            goto HANDLE_CLEANUP;
        }

        test_event_wait(&probe.callback_entered);

        close_thread = CreateThread(NULL, 0, db_close_thread_proc, &close_ctx, 0, NULL);
        if(expect_true(close_thread != NULL,
                       "close helper thread should start for concurrent close testing") != 0)
        {
            test_event_signal(&probe.callback_release);
            WaitForSingleObject(read_thread, INFINITE);
            CloseHandle(read_thread);
            rc = 1;
            goto HANDLE_CLEANUP;
        }

        test_event_wait(&probe.close_started);
        test_sleep_ms(50);
        if(expect_true(probe.close_finished == 0,
                       "ENT_DbCloseHandle should wait while an active read callback is still running") != 0)
        {
            test_event_signal(&probe.callback_release);
            WaitForSingleObject(read_thread, INFINITE);
            WaitForSingleObject(close_thread, INFINITE);
            CloseHandle(read_thread);
            CloseHandle(close_thread);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(ENT_DbOpen(db_handle) == ENT_DBS_IN_USE,
                       "ENT_DbOpen should reject a handle that is already closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            WaitForSingleObject(read_thread, INFINITE);
            WaitForSingleObject(close_thread, INFINITE);
            CloseHandle(read_thread);
            CloseHandle(close_thread);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(ENT_DbRead(db_handle,
                                  "SELECT name FROM test_user WHERE id = 1;",
                                  capture_single_name_row,
                                  &capture) == ENT_DBS_IN_USE,
                       "ENT_DbRead should reject a handle that is already closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            WaitForSingleObject(read_thread, INFINITE);
            WaitForSingleObject(close_thread, INFINITE);
            CloseHandle(read_thread);
            CloseHandle(close_thread);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(ENT_DbReadParams(db_handle,
                                        "SELECT name FROM test_user WHERE id = ?;",
                                        &read_param,
                                        1,
                                        capture_single_name_row,
                                        &capture) == ENT_DBS_IN_USE,
                       "ENT_DbReadParams should reject a handle that is already closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            WaitForSingleObject(read_thread, INFINITE);
            WaitForSingleObject(close_thread, INFINITE);
            CloseHandle(read_thread);
            CloseHandle(close_thread);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(ENT_DbWrite(db_handle,
                                   "INSERT INTO test_user(name) VALUES('frank');",
                                   NULL,
                                   NULL) == ENT_DBS_IN_USE,
                       "ENT_DbWrite should reject a handle that is already closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            WaitForSingleObject(read_thread, INFINITE);
            WaitForSingleObject(close_thread, INFINITE);
            CloseHandle(read_thread);
            CloseHandle(close_thread);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(ENT_DbWriteParams(db_handle,
                                         "INSERT INTO test_user(name) VALUES(?);",
                                         &write_param,
                                         1,
                                         NULL,
                                         NULL) == ENT_DBS_IN_USE,
                       "ENT_DbWriteParams should reject a handle that is already closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            WaitForSingleObject(read_thread, INFINITE);
            WaitForSingleObject(close_thread, INFINITE);
            CloseHandle(read_thread);
            CloseHandle(close_thread);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(iENT_DbReInit(db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) == ENT_DBS_IN_USE,
                       "iENT_DbReInit should reject a handle that is already closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            WaitForSingleObject(read_thread, INFINITE);
            WaitForSingleObject(close_thread, INFINITE);
            CloseHandle(read_thread);
            CloseHandle(close_thread);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(ENT_DbClose() == ENT_DBS_IN_USE,
                       "ENT_DbClose should reject the DB service while a live handle is closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            WaitForSingleObject(read_thread, INFINITE);
            WaitForSingleObject(close_thread, INFINITE);
            CloseHandle(read_thread);
            CloseHandle(close_thread);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(ENT_DbCloseHandle(&db_handle) == ENT_DBS_IN_USE,
                       "A second ENT_DbCloseHandle should report the handle as already closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            WaitForSingleObject(read_thread, INFINITE);
            WaitForSingleObject(close_thread, INFINITE);
            CloseHandle(read_thread);
            CloseHandle(close_thread);
            rc = 1;
            goto CLEANUP;
        }

        test_event_signal(&probe.callback_release);
        WaitForSingleObject(read_thread, INFINITE);
        WaitForSingleObject(close_thread, INFINITE);
        CloseHandle(read_thread);
        CloseHandle(close_thread);
    }
#else
    {
        pthread_t read_thread;
        pthread_t close_thread;
        if(expect_true(pthread_create(&read_thread, NULL, db_read_thread_proc, &read_ctx) == 0,
                       "read helper thread should start for concurrent close testing") != 0)
        {
            rc = 1;
            goto HANDLE_CLEANUP;
        }

        test_event_wait(&probe.callback_entered);

        if(expect_true(pthread_create(&close_thread, NULL, db_close_thread_proc, &close_ctx) == 0,
                       "close helper thread should start for concurrent close testing") != 0)
        {
            test_event_signal(&probe.callback_release);
            pthread_join(read_thread, NULL);
            rc = 1;
            goto HANDLE_CLEANUP;
        }

        test_event_wait(&probe.close_started);
        test_sleep_ms(50);
        if(expect_true(probe.close_finished == 0,
                       "ENT_DbCloseHandle should wait while an active read callback is still running") != 0)
        {
            test_event_signal(&probe.callback_release);
            pthread_join(read_thread, NULL);
            pthread_join(close_thread, NULL);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(ENT_DbOpen(db_handle) == ENT_DBS_IN_USE,
                       "ENT_DbOpen should reject a handle that is already closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            pthread_join(read_thread, NULL);
            pthread_join(close_thread, NULL);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(ENT_DbRead(db_handle,
                                  "SELECT name FROM test_user WHERE id = 1;",
                                  capture_single_name_row,
                                  &capture) == ENT_DBS_IN_USE,
                       "ENT_DbRead should reject a handle that is already closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            pthread_join(read_thread, NULL);
            pthread_join(close_thread, NULL);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(ENT_DbReadParams(db_handle,
                                        "SELECT name FROM test_user WHERE id = ?;",
                                        &read_param,
                                        1,
                                        capture_single_name_row,
                                        &capture) == ENT_DBS_IN_USE,
                       "ENT_DbReadParams should reject a handle that is already closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            pthread_join(read_thread, NULL);
            pthread_join(close_thread, NULL);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(ENT_DbWrite(db_handle,
                                   "INSERT INTO test_user(name) VALUES('frank');",
                                   NULL,
                                   NULL) == ENT_DBS_IN_USE,
                       "ENT_DbWrite should reject a handle that is already closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            pthread_join(read_thread, NULL);
            pthread_join(close_thread, NULL);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(ENT_DbWriteParams(db_handle,
                                         "INSERT INTO test_user(name) VALUES(?);",
                                         &write_param,
                                         1,
                                         NULL,
                                         NULL) == ENT_DBS_IN_USE,
                       "ENT_DbWriteParams should reject a handle that is already closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            pthread_join(read_thread, NULL);
            pthread_join(close_thread, NULL);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(iENT_DbReInit(db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) == ENT_DBS_IN_USE,
                       "iENT_DbReInit should reject a handle that is already closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            pthread_join(read_thread, NULL);
            pthread_join(close_thread, NULL);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(ENT_DbClose() == ENT_DBS_IN_USE,
                       "ENT_DbClose should reject the DB service while a live handle is closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            pthread_join(read_thread, NULL);
            pthread_join(close_thread, NULL);
            rc = 1;
            goto CLEANUP;
        }
        if(expect_true(ENT_DbCloseHandle(&db_handle) == ENT_DBS_IN_USE,
                       "A second ENT_DbCloseHandle should report the handle as already closing") != 0)
        {
            test_event_signal(&probe.callback_release);
            pthread_join(read_thread, NULL);
            pthread_join(close_thread, NULL);
            rc = 1;
            goto CLEANUP;
        }

        test_event_signal(&probe.callback_release);
        pthread_join(read_thread, NULL);
        pthread_join(close_thread, NULL);
    }
#endif

    if(expect_true(read_ctx.status == ENT_SYS_NORMAL,
                   "ENT_DbRead should complete successfully after the blocked callback is released") != 0)
    {
        rc = 1;
        goto CLEANUP;
    }

    if(expect_true(close_ctx.status == ENT_SYS_NORMAL,
                   "ENT_DbCloseHandle should complete successfully after the active read finishes") != 0)
    {
        rc = 1;
        goto CLEANUP;
    }

    if(expect_true(probe.callback_calls == 1,
                   "blocking read callback should run exactly once during concurrent close testing") != 0)
    {
        rc = 1;
        goto CLEANUP;
    }

    cleanup_temp_db_path(db_path);
    if(expect_true(ENT_DbClose() == 0,
                   "ENT_DbClose should succeed after concurrent close testing") != 0)
    {
        rc = 1;
        goto CLEANUP_NO_DB;
    }

    test_event_destroy(&probe.callback_entered);
    test_event_destroy(&probe.callback_release);
    test_event_destroy(&probe.close_started);
    return 0;

HANDLE_CLEANUP:
    if(db_handle != NULL)
    {
        ENT_DbCloseHandle(&db_handle);
    }
CLEANUP:
    test_event_signal(&probe.callback_release);
    cleanup_temp_db_path(db_path);
    ENT_DbClose();
CLEANUP_NO_DB:
    test_event_destroy(&probe.callback_entered);
    test_event_destroy(&probe.callback_release);
    test_event_destroy(&probe.close_started);
    return rc;
}

static int test_db_reinit_rejects_active_read(void)
{
    char db_path[512];
    DB_HANDLE db_handle = NULL;
    DB_CLOSE_WAIT_PROBE probe;
    DB_READ_THREAD_CTX read_ctx;
    MSG_ID_T init_sts = 0;
    int rc = 0;

    memset(db_path, 0, sizeof(db_path));
    memset(&probe, 0, sizeof(probe));
    memset(&read_ctx, 0, sizeof(read_ctx));

    if(prepare_temp_db_path(db_path, sizeof(db_path)) != 0)
    {
        return 1;
    }

    if(test_event_init(&probe.callback_entered) != 0 ||
       test_event_init(&probe.callback_release) != 0 ||
       test_event_init(&probe.close_started) != 0)
    {
        test_event_destroy(&probe.callback_entered);
        test_event_destroy(&probe.callback_release);
        test_event_destroy(&probe.close_started);
        cleanup_temp_db_path(db_path);
        return 1;
    }

    init_sts = reset_db_service();
    if(expect_true(init_sts == ENT_SYS_NORMAL || init_sts == ENT_SYS_ALREADY_INITIALIZED,
                   "ENT_DbInit should initialize the DB service before concurrent reinit testing") != 0)
    {
        rc = 1;
        goto CLEANUP;
    }

    if(expect_true(ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) == 0,
                   "ENT_DbInitHandle should create a SQLite handle for concurrent reinit testing") != 0)
    {
        rc = 1;
        goto CLEANUP;
    }

    if(expect_true(ENT_DbWrite(db_handle, "CREATE TABLE test_user(id INTEGER PRIMARY KEY, name TEXT NOT NULL);", NULL, NULL) == 0,
                   "ENT_DbWrite should create a SQLite table for concurrent reinit testing") != 0)
    {
        rc = 1;
        goto HANDLE_CLEANUP;
    }

    if(expect_true(ENT_DbWrite(db_handle, "INSERT INTO test_user(name) VALUES('mallory');", NULL, NULL) == 0,
                   "ENT_DbWrite should insert a SQLite row for concurrent reinit testing") != 0)
    {
        rc = 1;
        goto HANDLE_CLEANUP;
    }

    read_ctx.db_handle = db_handle;
    read_ctx.probe = &probe;
    read_ctx.status = ENT_DBS_RESULT_FAILED;

#ifdef _WIN32
    {
        HANDLE read_thread = CreateThread(NULL, 0, db_read_thread_proc, &read_ctx, 0, NULL);
        if(expect_true(read_thread != NULL,
                       "read helper thread should start for concurrent reinit testing") != 0)
        {
            rc = 1;
            goto HANDLE_CLEANUP;
        }

        test_event_wait(&probe.callback_entered);

        if(expect_true(iENT_DbReInit(db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) == ENT_DBS_IN_USE,
                       "iENT_DbReInit should reject a handle that is busy with an active read") != 0)
        {
            test_event_signal(&probe.callback_release);
            WaitForSingleObject(read_thread, INFINITE);
            CloseHandle(read_thread);
            rc = 1;
            goto HANDLE_CLEANUP;
        }

        test_event_signal(&probe.callback_release);
        WaitForSingleObject(read_thread, INFINITE);
        CloseHandle(read_thread);
    }
#else
    {
        pthread_t read_thread;
        if(expect_true(pthread_create(&read_thread, NULL, db_read_thread_proc, &read_ctx) == 0,
                       "read helper thread should start for concurrent reinit testing") != 0)
        {
            rc = 1;
            goto HANDLE_CLEANUP;
        }

        test_event_wait(&probe.callback_entered);

        if(expect_true(iENT_DbReInit(db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) == ENT_DBS_IN_USE,
                       "iENT_DbReInit should reject a handle that is busy with an active read") != 0)
        {
            test_event_signal(&probe.callback_release);
            pthread_join(read_thread, NULL);
            rc = 1;
            goto HANDLE_CLEANUP;
        }

        test_event_signal(&probe.callback_release);
        pthread_join(read_thread, NULL);
    }
#endif

    if(expect_true(read_ctx.status == ENT_SYS_NORMAL,
                   "ENT_DbRead should complete successfully after reinit rejection testing") != 0)
    {
        rc = 1;
        goto HANDLE_CLEANUP;
    }

    if(expect_true(probe.callback_calls == 1,
                   "blocking read callback should run exactly once during concurrent reinit testing") != 0)
    {
        rc = 1;
        goto HANDLE_CLEANUP;
    }

HANDLE_CLEANUP:
    if(db_handle != NULL)
    {
        if(expect_true(ENT_DbCloseHandle(&db_handle) == 0,
                       "ENT_DbCloseHandle should close the SQLite handle after concurrent reinit testing") != 0)
        {
            rc = 1;
        }
    }
CLEANUP:
    test_event_signal(&probe.callback_release);
    cleanup_temp_db_path(db_path);
    if(expect_true(ENT_DbClose() == 0,
                   "ENT_DbClose should close the DB service after concurrent reinit testing") != 0)
    {
        rc = 1;
    }
    test_event_destroy(&probe.callback_entered);
    test_event_destroy(&probe.callback_release);
    test_event_destroy(&probe.close_started);
    return rc;
}

static int test_sqlite_open_rejects_missing_database_path(void)
{
    DB_HANDLE db_handle = NULL;
    MSG_ID_T init_sts = 0;

    init_sts = reset_db_service();
    if(expect_true(init_sts == ENT_SYS_NORMAL || init_sts == ENT_SYS_ALREADY_INITIALIZED,
                   "ENT_DbInit should initialize the DB service") != 0)
    {
        return 1;
    }

    if(expect_true(ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, NULL, NULL, NULL, 0) == 0,
                   "ENT_DbInitHandle should create a SQLite handle without opening it yet") != 0)
    {
        ENT_DbClose();
        return 1;
    }

    if(expect_true(ENT_DbOpen(db_handle) == ENT_DBS_BAD_ARGUMENT,
                   "ENT_DbOpen should reject a SQLite handle without a database path") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        return 1;
    }

    if(expect_true(ENT_DbCloseHandle(&db_handle) == 0,
                   "ENT_DbCloseHandle should clean up a closed SQLite handle") != 0)
    {
        ENT_DbClose();
        return 1;
    }

    return expect_true(ENT_DbClose() == 0,
                       "ENT_DbClose should close the DB service after the missing-path test");
}

static int test_sqlite_open_is_idempotent(void)
{
    char db_path[512];
    DB_HANDLE db_handle = NULL;
    MSG_ID_T init_sts = 0;

    memset(db_path, 0, sizeof(db_path));

    if(prepare_temp_db_path(db_path, sizeof(db_path)) != 0)
    {
        return 1;
    }

    init_sts = reset_db_service();
    if(expect_true(init_sts == ENT_SYS_NORMAL || init_sts == ENT_SYS_ALREADY_INITIALIZED,
                   "ENT_DbInit should initialize the DB service before idempotent open testing") != 0)
    {
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) == 0,
                   "ENT_DbInitHandle should create a SQLite handle for idempotent open testing") != 0)
    {
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(ENT_DbOpen(db_handle) == 0,
                   "ENT_DbOpen should open a valid SQLite handle") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    {
        MSG_ID_T reopen_sts = ENT_DbOpen(db_handle);
        if(expect_true(reopen_sts == 0,
                   "ENT_DbOpen should treat an already-open SQLite handle as success") != 0)
        {
            ENT_DbCloseHandle(&db_handle);
            ENT_DbClose();
            cleanup_temp_db_path(db_path);
            return 1;
        }
    }

    if(expect_true(ENT_DbCloseHandle(&db_handle) == 0,
                   "ENT_DbCloseHandle should close the SQLite handle after idempotent open testing") != 0)
    {
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    cleanup_temp_db_path(db_path);
    return expect_true(ENT_DbClose() == 0,
                       "ENT_DbClose should close the DB service after idempotent open testing");
}

static int test_sqlite_write_and_read_roundtrip(void)
{
    char db_path[512];
    DB_HANDLE db_handle = NULL;
    DB_READ_CAPTURE capture;
    MSG_ID_T init_sts = 0;

    memset(&capture, 0, sizeof(capture));
    memset(db_path, 0, sizeof(db_path));

    if(prepare_temp_db_path(db_path, sizeof(db_path)) != 0)
    {
        return 1;
    }

    init_sts = reset_db_service();
    if(expect_true(init_sts == ENT_SYS_NORMAL || init_sts == ENT_SYS_ALREADY_INITIALIZED,
                   "ENT_DbInit should initialize the DB service") != 0)
    {
        return 1;
    }

    if(expect_true(ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) == 0,
                   "ENT_DbInitHandle should create a SQLite handle") != 0)
    {
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(ENT_DbWrite(db_handle, "CREATE TABLE test_user(id INTEGER PRIMARY KEY, name TEXT NOT NULL);", NULL, NULL) == 0,
                   "ENT_DbWrite should create a SQLite table") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(ENT_DbWrite(db_handle, "INSERT INTO test_user(name) VALUES('alice');", NULL, NULL) == 0,
                   "ENT_DbWrite should insert a SQLite row") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

#if ENT_ENABLE_SQLITE && ENT_SQLITE_FOUND && SQLITE_VERSION_NUMBER >= 3035000
    {
        MSG_ID_T returningStatus = ENT_DbWriteParams(db_handle,
                                                     "INSERT INTO test_user(name) VALUES('bob'),('carol') RETURNING id;",
                                                     NULL,
                                                     0,
                                                     NULL,
                                                     NULL);
        if(returningStatus != ENT_SYS_NORMAL)
        {
            fprintf(stderr, "SQLite RETURNING write status: %d\n", returningStatus);
        }
        if(expect_true(returningStatus == ENT_SYS_NORMAL,
                   "ENT_DbWriteParams should finish a SQLite write statement that returns rows") != 0)
        {
            ENT_DbCloseHandle(&db_handle);
            ENT_DbClose();
            cleanup_temp_db_path(db_path);
            return 1;
        }
    }

    memset(&capture, 0, sizeof(capture));
    if(expect_true(ENT_DbRead(db_handle,
                              "SELECT CAST(COUNT(*) AS TEXT) AS name FROM test_user;",
                              capture_single_name_row,
                              &capture) == 0,
                   "ENT_DbRead should work after draining a SQLite RETURNING statement") != 0 ||
       expect_true(strcmp(capture.name, "3") == 0,
                   "ENT_DbWrite should retain every row from a multi-row RETURNING statement") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }
#endif

    if(expect_true(ENT_DbWriteParams(db_handle,
                                    "SELECT 1 UNION ALL SELECT abs(-9223372036854775808);",
                                    NULL,
                                    0,
                                    NULL,
                                    NULL) == ENT_DBS_EXEC_FAILED,
                   "ENT_DbWriteParams should report errors raised after the first returned row") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    memset(&capture, 0, sizeof(capture));
    if(expect_true(ENT_DbRead(db_handle,
                              "SELECT name FROM test_user WHERE id = 1;",
                              capture_single_name_row,
                              &capture) == 0,
                   "ENT_DbRead should fetch the inserted SQLite row") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(capture.called == 1, "ENT_DbRead should invoke the SQLite callback once") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(capture.column_num == 1, "ENT_DbRead should return one selected column") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(strcmp(capture.name, "alice") == 0, "ENT_DbRead should return the inserted row contents") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(ENT_DbCloseHandle(&db_handle) == 0,
                   "ENT_DbCloseHandle should close an open SQLite handle") != 0)
    {
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    cleanup_temp_db_path(db_path);
    return expect_true(ENT_DbClose() == 0,
                       "ENT_DbClose should close the DB service after the SQLite roundtrip");
}

static int test_sqlite_write_rejects_invalid_sql(void)
{
    char db_path[512];
    DB_HANDLE db_handle = NULL;
    MSG_ID_T init_sts = 0;

    memset(db_path, 0, sizeof(db_path));

    if(prepare_temp_db_path(db_path, sizeof(db_path)) != 0)
    {
        return 1;
    }

    init_sts = reset_db_service();
    if(expect_true(init_sts == ENT_SYS_NORMAL || init_sts == ENT_SYS_ALREADY_INITIALIZED,
                   "ENT_DbInit should initialize the DB service") != 0)
    {
        return 1;
    }

    if(expect_true(ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) == 0,
                   "ENT_DbInitHandle should create a SQLite handle for invalid SQL testing") != 0)
    {
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(ENT_DbWrite(db_handle, "THIS IS NOT SQL", NULL, NULL) == ENT_DBS_QUERY_FAILED,
                   "ENT_DbWrite should return a query failure when SQLite rejects invalid SQL") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(ENT_DbCloseHandle(&db_handle) == 0,
                   "ENT_DbCloseHandle should close the SQLite handle after invalid SQL") != 0)
    {
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    cleanup_temp_db_path(db_path);
    return expect_true(ENT_DbClose() == 0,
                       "ENT_DbClose should close the DB service after the invalid SQL test");
}

static int test_sqlite_result_text_conversion_failure(void)
{
#if !ENT_ENABLE_SQLITE || !ENT_SQLITE_FOUND
    return 0;
#else
    DB_HANDLE db_handle = NULL;
    DB_READ_CAPTURE capture;
    MSG_ID_T sts;
    int rc = 1;

    memset(&capture, 0, sizeof(capture));
    if(reset_db_service() != ENT_SYS_NORMAL ||
       ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, ":memory:", NULL, NULL, 0) != ENT_SYS_NORMAL ||
       ENT_DbOpen(db_handle) != ENT_SYS_NORMAL ||
       ENT_DbWrite(db_handle, "CREATE TABLE test_name(name TEXT NOT NULL);", NULL, NULL) != ENT_SYS_NORMAL ||
       ENT_DbWrite(db_handle, "INSERT INTO test_name(name) VALUES('alice');", NULL, NULL) != ENT_SYS_NORMAL)
    {
        goto END_OF_ROUTINE;
    }

    iENT_DbSqliteTestFailNextText();
    sts = ENT_DbReadParams(db_handle, "SELECT name FROM test_name;", NULL, 0,
                           capture_single_name_row, &capture);
    if(expect_true(sts == ENT_DBS_ALLOC_FAILED,
                   "a non-NULL cell text conversion failure should fail the read") != 0 ||
       expect_true(capture.called == 0,
                   "a text conversion failure must not invoke the result callback") != 0)
    {
        goto END_OF_ROUTINE;
    }
    rc = 0;

END_OF_ROUTINE:
    if(db_handle != NULL)
    {
        ENT_DbCloseHandle(&db_handle);
    }
    ENT_DbClose();
    return rc;
#endif
}

static int test_sqlite_read_rejects_callback_without_user_data(void)
{
    char db_path[512];
    DB_HANDLE db_handle = NULL;
    DB_READ_CAPTURE capture;
    MSG_ID_T init_sts = 0;

    memset(&capture, 0, sizeof(capture));
    memset(db_path, 0, sizeof(db_path));

    if(prepare_temp_db_path(db_path, sizeof(db_path)) != 0)
    {
        return 1;
    }

    init_sts = reset_db_service();
    if(expect_true(init_sts == ENT_SYS_NORMAL || init_sts == ENT_SYS_ALREADY_INITIALIZED,
                   "ENT_DbInit should initialize the DB service") != 0)
    {
        return 1;
    }

    if(expect_true(ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) == 0,
                   "ENT_DbInitHandle should create a SQLite handle for callback validation") != 0)
    {
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(ENT_DbWrite(db_handle, "CREATE TABLE test_user(id INTEGER PRIMARY KEY, name TEXT NOT NULL);", NULL, NULL) == 0,
                   "ENT_DbWrite should create a SQLite table for callback validation") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(ENT_DbWrite(db_handle, "INSERT INTO test_user(name) VALUES('bob');", NULL, NULL) == 0,
                   "ENT_DbWrite should insert a SQLite row for callback validation") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(ENT_DbRead(db_handle,
                              "SELECT name FROM test_user WHERE id = 1;",
                              capture_single_name_row,
                              NULL) == ENT_DBS_BAD_ARGUMENT,
                   "ENT_DbRead should fail when a callback is provided without user data") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(capture.called == 0,
                   "ENT_DbRead should not populate caller state when SQLite aborts the callback") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    if(expect_true(ENT_DbCloseHandle(&db_handle) == 0,
                   "ENT_DbCloseHandle should close the SQLite handle after callback validation") != 0)
    {
        ENT_DbClose();
        cleanup_temp_db_path(db_path);
        return 1;
    }

    cleanup_temp_db_path(db_path);
    return expect_true(ENT_DbClose() == 0,
                       "ENT_DbClose should close the DB service after the callback validation test");
}

static int test_pgsql_handle_lifecycle(void)
{
    DB_HANDLE db_handle = NULL;
    MSG_ID_T sts = 0;

    sts = reset_db_service();
    if(expect_true(sts == 0 || sts == 1,
                   "ENT_DbInit should initialize the DB service") != 0)
    {
        return 1;
    }

    sts = ENT_DbInitHandle(&db_handle, PGSQL_TYPE, "127.0.0.1", "test", "root", "123456", 5432);
#if ENT_ENABLE_PGSQL && ENT_PGSQL_FOUND
    if(expect_true(sts == ENT_SYS_NORMAL && db_handle != NULL,
                   "ENT_DbInitHandle should create a PgSQL handle when the backend is enabled") != 0)
    {
        ENT_DbClose();
        return 1;
    }

    if(expect_true(ENT_DbCloseHandle(&db_handle) == ENT_SYS_NORMAL,
                   "ENT_DbCloseHandle should clean up the PgSQL handle") != 0 ||
       expect_true(db_handle == NULL,
                   "ENT_DbCloseHandle should clear a successfully closed PgSQL handle") != 0)
    {
        ENT_DbClose();
        return 1;
    }
#else
    if(expect_true(sts == ENT_DBS_UNSUPPORTED,
                   "ENT_DbInitHandle should reject PgSQL when the backend is disabled") != 0 ||
       expect_true(db_handle == NULL,
                   "A disabled PgSQL backend must not return a live handle") != 0)
    {
        ENT_DbClose();
        return 1;
    }
#endif

    return expect_true(ENT_DbClose() == 0,
                       "ENT_DbClose should close the DB service after the PgSQL lifecycle test");
}

#if ENT_ENABLE_PGSQL
static int test_pgsql_roundtrip_if_configured(void)
{
    DB_HANDLE db_handle = NULL;
    DB_READ_CAPTURE capture;
    MSG_ID_T sts = 0;
    char host[256];
    char database[256];
    char user[256];
    char passwd[256];
    int port;

    host[0] = '\0';
    database[0] = '\0';
    user[0] = '\0';
    passwd[0] = '\0';
    read_env_or_null("ENT_PGSQL_HOST", host, sizeof(host));
    read_env_or_null("ENT_PGSQL_DB", database, sizeof(database));
    read_env_or_null("ENT_PGSQL_USER", user, sizeof(user));
    read_env_or_null("ENT_PGSQL_PASSWORD", passwd, sizeof(passwd));
    port = read_env_or_default_int("ENT_PGSQL_PORT", 5432);

    if(host[0] == '\0' || database[0] == '\0' || user[0] == '\0')
    {
        printf("PgSQL integration test skipped: set ENT_PGSQL_HOST, ENT_PGSQL_DB, and ENT_PGSQL_USER to run it.\n");
        return 0;
    }

    memset(&capture, 0, sizeof(capture));

    sts = reset_db_service();
    if(expect_true(sts == 0 || sts == 1,
                   "ENT_DbInit should initialize the DB service") != 0)
    {
        return 1;
    }

    sts = ENT_DbInitHandle(&db_handle, PGSQL_TYPE, host, database, user, passwd, port);
    if(expect_true(sts == 0 && db_handle != NULL,
                   "ENT_DbInitHandle should create a PgSQL handle for the integration test") != 0)
    {
        ENT_DbClose();
        return 1;
    }

    sts = ENT_DbOpen(db_handle);
    if(expect_true(sts == 0,
                   "ENT_DbOpen should connect to PostgreSQL when the integration environment is configured") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        return 1;
    }

    if(expect_true(ENT_DbWrite(db_handle,
                               "CREATE TEMP TABLE ent_pgsql_test_user(id SERIAL PRIMARY KEY, name TEXT NOT NULL);",
                               NULL,
                               NULL) == 0,
                   "ENT_DbWrite should create a PostgreSQL temp table") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        return 1;
    }

    if(expect_true(ENT_DbWrite(db_handle,
                               "INSERT INTO ent_pgsql_test_user(name) VALUES('carol');",
                               NULL,
                               NULL) == 0,
                   "ENT_DbWrite should insert a PostgreSQL row") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        return 1;
    }

    if(expect_true(ENT_DbRead(db_handle,
                              "SELECT name FROM ent_pgsql_test_user WHERE id = 1;",
                              capture_single_name_row,
                              &capture) == 0,
                   "ENT_DbRead should fetch the inserted PostgreSQL row") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        return 1;
    }

    if(expect_true(capture.called == 1,
                   "ENT_DbRead should invoke the PostgreSQL callback once") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        return 1;
    }

    if(expect_true(capture.column_num == 1,
                   "ENT_DbRead should return a single PostgreSQL column") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        return 1;
    }

    if(expect_true(strcmp(capture.name, "carol") == 0,
                   "ENT_DbRead should return the inserted PostgreSQL row contents") != 0)
    {
        ENT_DbCloseHandle(&db_handle);
        ENT_DbClose();
        return 1;
    }

    if(expect_true(ENT_DbCloseHandle(&db_handle) == 0,
                   "ENT_DbCloseHandle should close the PostgreSQL handle after the roundtrip") != 0)
    {
        ENT_DbClose();
        return 1;
    }

    return expect_true(ENT_DbClose() == 0,
                       "ENT_DbClose should close the DB service after the PostgreSQL roundtrip");
}
#endif

typedef struct DB_TEXT_CAPTURE
{
    int called;
    char text[128];
} DB_TEXT_CAPTURE;

static void capture_first_text(char** fields, char** row_res, long long row_num,
                               int column_num, void* user_data)
{
    DB_TEXT_CAPTURE* capture = (DB_TEXT_CAPTURE*)user_data;
    (void)fields;
    (void)row_num;
    if(capture == NULL || row_res == NULL || column_num <= 0 || row_res[0] == NULL)
    {
        return;
    }
    capture->called++;
    snprintf(capture->text, sizeof(capture->text), "%s", row_res[0]);
}

static int read_text(DB_HANDLE db_handle, const char* sql, char* out, size_t out_size)
{
    DB_TEXT_CAPTURE capture;
    memset(&capture, 0, sizeof(capture));
    if(ENT_DbRead(db_handle, sql, capture_first_text, &capture) != ENT_SYS_NORMAL ||
       capture.called == 0 || out == NULL || out_size == 0)
    {
        return 1;
    }
    {
        size_t length = strlen(capture.text);
        if(length >= out_size)
        {
            length = out_size - 1;
        }
        memcpy(out, capture.text, length);
        out[length] = '\0';
    }
    return 0;
}

static int test_sqlite_transaction_commit_and_rollback(void)
{
#if !ENT_ENABLE_SQLITE || !ENT_SQLITE_FOUND
    return 0;
#else
    char db_path[512];
    char value[64];
    DB_HANDLE db_handle = NULL;
    int rc = 1;

    memset(db_path, 0, sizeof(db_path));
    if(prepare_temp_db_path(db_path, sizeof(db_path)) != 0)
    {
        return 1;
    }
    if(reset_db_service() != ENT_SYS_NORMAL ||
       ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) != ENT_SYS_NORMAL ||
       ENT_DbWrite(db_handle, "CREATE TABLE test_user(id INTEGER PRIMARY KEY, name TEXT NOT NULL);", NULL, NULL) != ENT_SYS_NORMAL)
    {
        goto CLEANUP;
    }

    if(expect_true(ENT_DbBegin(db_handle, ENT_DB_TXN_IMMEDIATE_E) == ENT_SYS_NORMAL,
                   "ENT_DbBegin should start an immediate SQLite transaction") != 0 ||
       expect_true(ENT_DbBegin(db_handle, ENT_DB_TXN_DEFERRED_E) == ENT_DBS_IN_USE,
                   "ENT_DbBegin should reject a nested transaction") != 0 ||
       expect_true(ENT_DbWrite(db_handle, "INSERT INTO test_user(name) VALUES('alice');", NULL, NULL) == ENT_SYS_NORMAL,
                   "ENT_DbWrite should run inside a transaction") != 0 ||
       expect_true(ENT_DbCommit(db_handle) == ENT_SYS_NORMAL,
                   "ENT_DbCommit should commit a SQLite transaction") != 0)
    {
        goto CLEANUP;
    }

    if(read_text(db_handle, "SELECT CAST(COUNT(*) AS TEXT) FROM test_user;", value, sizeof(value)) != 0 ||
       expect_true(strcmp(value, "1") == 0, "committed transaction should retain one row") != 0)
    {
        goto CLEANUP;
    }

    if(expect_true(ENT_DbBegin(db_handle, ENT_DB_TXN_DEFERRED_E) == ENT_SYS_NORMAL,
                   "ENT_DbBegin should start a deferred transaction") != 0 ||
       expect_true(ENT_DbWrite(db_handle, "INSERT INTO test_user(name) VALUES('bob');", NULL, NULL) == ENT_SYS_NORMAL,
                   "ENT_DbWrite should run inside a deferred transaction") != 0 ||
       expect_true(ENT_DbRollback(db_handle) == ENT_SYS_NORMAL,
                   "ENT_DbRollback should roll back a SQLite transaction") != 0)
    {
        goto CLEANUP;
    }

    if(read_text(db_handle, "SELECT CAST(COUNT(*) AS TEXT) FROM test_user;", value, sizeof(value)) != 0 ||
       expect_true(strcmp(value, "1") == 0, "rolled back transaction should discard its row") != 0 ||
       expect_true(ENT_DbCommit(db_handle) == ENT_DBS_IN_USE,
                   "ENT_DbCommit should reject a handle without an active transaction") != 0 ||
       expect_true(ENT_DbRollback(db_handle) == ENT_DBS_IN_USE,
                   "ENT_DbRollback should reject a handle without an active transaction") != 0 ||
       expect_true(ENT_DbBegin(db_handle, (ENT_DB_TXN_MODE)99) == ENT_DBS_BAD_ARGUMENT,
                   "ENT_DbBegin should reject an invalid transaction mode") != 0)
    {
        goto CLEANUP;
    }
    rc = 0;

CLEANUP:
    if(db_handle != NULL)
    {
        ENT_DbCloseHandle(&db_handle);
    }
    ENT_DbClose();
    cleanup_temp_db_path(db_path);
    return rc;
#endif
}

static int test_db_reinit_rejects_active_transaction(void)
{
#if !ENT_ENABLE_SQLITE || !ENT_SQLITE_FOUND
    return 0;
#else
    char db_path[512];
    DB_HANDLE db_handle = NULL;
    int rc = 1;

    memset(db_path, 0, sizeof(db_path));
    if(prepare_temp_db_path(db_path, sizeof(db_path)) != 0)
    {
        return 1;
    }
    if(reset_db_service() != ENT_SYS_NORMAL ||
       ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) != ENT_SYS_NORMAL ||
       ENT_DbBegin(db_handle, ENT_DB_TXN_IMMEDIATE_E) != ENT_SYS_NORMAL)
    {
        goto CLEANUP;
    }
    if(expect_true(iENT_DbReInit(db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) == ENT_DBS_IN_USE,
                   "iENT_DbReInit should reject an active transaction") != 0 ||
       expect_true(ENT_DbRollback(db_handle) == ENT_SYS_NORMAL,
                   "transaction cleanup after reinit rejection should succeed") != 0)
    {
        goto CLEANUP;
    }
    rc = 0;

CLEANUP:
    if(db_handle != NULL)
    {
        ENT_DbCloseHandle(&db_handle);
    }
    ENT_DbClose();
    cleanup_temp_db_path(db_path);
    return rc;
#endif
}

static int test_sqlite_transaction_close_rolls_back(void)
{
#if !ENT_ENABLE_SQLITE || !ENT_SQLITE_FOUND
    return 0;
#else
    char db_path[512];
    char value[64];
    DB_HANDLE db_handle = NULL;
    int rc = 1;

    memset(db_path, 0, sizeof(db_path));
    if(prepare_temp_db_path(db_path, sizeof(db_path)) != 0)
    {
        return 1;
    }
    if(reset_db_service() != ENT_SYS_NORMAL ||
       ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) != ENT_SYS_NORMAL ||
       ENT_DbWrite(db_handle, "CREATE TABLE test_user(id INTEGER PRIMARY KEY, name TEXT NOT NULL);", NULL, NULL) != ENT_SYS_NORMAL ||
       ENT_DbBegin(db_handle, ENT_DB_TXN_IMMEDIATE_E) != ENT_SYS_NORMAL ||
       ENT_DbWrite(db_handle, "INSERT INTO test_user(name) VALUES('discarded');", NULL, NULL) != ENT_SYS_NORMAL)
    {
        goto CLEANUP;
    }
    if(expect_true(ENT_DbCloseHandle(&db_handle) == ENT_SYS_NORMAL,
                   "ENT_DbCloseHandle should roll back and close an active transaction") != 0 ||
       expect_true(db_handle == NULL, "ENT_DbCloseHandle should clear the closed handle") != 0 ||
       ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) != ENT_SYS_NORMAL)
    {
        goto CLEANUP;
    }
    if(read_text(db_handle, "SELECT CAST(COUNT(*) AS TEXT) FROM test_user;", value, sizeof(value)) != 0 ||
       expect_true(strcmp(value, "0") == 0, "close should roll back the uncommitted row") != 0)
    {
        goto CLEANUP;
    }
    rc = 0;

CLEANUP:
    if(db_handle != NULL)
    {
        ENT_DbCloseHandle(&db_handle);
    }
    ENT_DbClose();
    cleanup_temp_db_path(db_path);
    return rc;
#endif
}

static int test_sqlite_options_apply_and_validate(void)
{
#if !ENT_ENABLE_SQLITE || !ENT_SQLITE_FOUND
    return 0;
#else
    char db_path[512];
    char value[64];
    DB_HANDLE db_handle = NULL;
    ENT_DB_SQLITE_OPTIONS sqlite;
    ENT_DB_OPTIONS options;
    int rc = 1;

    memset(db_path, 0, sizeof(db_path));
    if(prepare_temp_db_path(db_path, sizeof(db_path)) != 0)
    {
        return 1;
    }
    if(reset_db_service() != ENT_SYS_NORMAL ||
       ENT_DbInitHandle(&db_handle, SQLITE_TYPE, NULL, db_path, NULL, NULL, 0) != ENT_SYS_NORMAL)
    {
        goto CLEANUP;
    }

    memset(&sqlite, 0, sizeof(sqlite));
    sqlite.structSize = sizeof(sqlite);
    sqlite.fields = ENT_DB_SQLITE_OPT_ALL;
    sqlite.journalMode = ENT_DB_SQLITE_JOURNAL_WAL_E;
    sqlite.synchronous = ENT_DB_SQLITE_SYNC_NORMAL_E;
    sqlite.tempStore = ENT_DB_SQLITE_TEMP_MEMORY_E;
    sqlite.busyTimeoutMs = 2500;
    sqlite.foreignKeys = 1;
    sqlite.cacheSizeKib = -4096;
    memset(&options, 0, sizeof(options));
    options.structSize = sizeof(options);
    options.kind = ENT_DB_OPTION_SQLITE_E;
    options.value = &sqlite;
    if(expect_true(ENT_DbSetOptions(db_handle, &options) == ENT_SYS_NORMAL,
                   "ENT_DbSetOptions should apply SQLite session options") != 0)
    {
        goto CLEANUP;
    }

    if(read_text(db_handle, "PRAGMA journal_mode;", value, sizeof(value)) != 0 ||
       expect_true(strcmp(value, "wal") == 0, "journal_mode should be WAL") != 0 ||
       read_text(db_handle, "PRAGMA synchronous;", value, sizeof(value)) != 0 ||
       expect_true(strcmp(value, "1") == 0, "synchronous should be NORMAL") != 0 ||
       read_text(db_handle, "PRAGMA temp_store;", value, sizeof(value)) != 0 ||
       expect_true(strcmp(value, "2") == 0, "temp_store should be MEMORY") != 0 ||
       read_text(db_handle, "PRAGMA foreign_keys;", value, sizeof(value)) != 0 ||
       expect_true(strcmp(value, "1") == 0, "foreign_keys should be ON") != 0 ||
       read_text(db_handle, "PRAGMA cache_size;", value, sizeof(value)) != 0 ||
       expect_true(strcmp(value, "-4096") == 0, "cache_size should be -4096") != 0)
    {
        goto CLEANUP;
    }

    sqlite.fields = ENT_DB_SQLITE_OPT_BUSY_TIMEOUT;
    sqlite.busyTimeoutMs = 100;
    iENT_DbSqliteTestFailNextBusyTimeout();
    if(expect_true(ENT_DbSetOptions(db_handle, &options) == ENT_DBS_EXEC_FAILED,
                   "ENT_DbSetOptions should propagate busy_timeout failures") != 0)
    {
        goto CLEANUP;
    }

    sqlite.fields = ENT_DB_SQLITE_OPT_CACHE_SIZE;
    sqlite.cacheSizeKib = 4096;
    if(expect_true(ENT_DbSetOptions(db_handle, &options) == ENT_SYS_NORMAL,
                   "ENT_DbSetOptions should convert a positive cacheSizeKib to KiB form") != 0 ||
       read_text(db_handle, "PRAGMA cache_size;", value, sizeof(value)) != 0 ||
       expect_true(strcmp(value, "-4096") == 0, "positive cacheSizeKib should become -4096") != 0)
    {
        goto CLEANUP;
    }
    sqlite.cacheSizeKib = 0;
    if(expect_true(ENT_DbSetOptions(db_handle, &options) == ENT_DBS_BAD_PARAMS,
                   "ENT_DbSetOptions should reject a zero cacheSizeKib") != 0)
    {
        goto CLEANUP;
    }

    sqlite.fields = ENT_DB_SQLITE_OPT_JOURNAL_MODE;
    sqlite.journalMode = ENT_DB_SQLITE_JOURNAL_DELETE_E;
    if(expect_true(ENT_DbSetOptions(db_handle, &options) == ENT_SYS_NORMAL,
                   "ENT_DbSetOptions should allow returning to DELETE journal mode") != 0 ||
       read_text(db_handle, "PRAGMA journal_mode;", value, sizeof(value)) != 0 ||
       expect_true(strcmp(value, "delete") == 0, "journal_mode should return to delete") != 0)
    {
        goto CLEANUP;
    }

    options.structSize = 0;
    if(expect_true(ENT_DbSetOptions(db_handle, &options) == ENT_DBS_BAD_PARAMS,
                   "ENT_DbSetOptions should reject an invalid wrapper struct size") != 0)
    {
        goto CLEANUP;
    }
    options.structSize = sizeof(options);
    sqlite.structSize = 0;
    if(expect_true(ENT_DbSetOptions(db_handle, &options) == ENT_DBS_BAD_PARAMS,
                   "ENT_DbSetOptions should reject an invalid payload struct size") != 0)
    {
        goto CLEANUP;
    }
    sqlite.structSize = sizeof(sqlite);
    options.value = NULL;
    if(expect_true(ENT_DbSetOptions(db_handle, &options) == ENT_DBS_BAD_PARAMS,
                   "ENT_DbSetOptions should reject a NULL payload") != 0)
    {
        goto CLEANUP;
    }
    options.value = &sqlite;
    options.kind = (ENT_DB_OPTION_KIND)99;
    if(expect_true(ENT_DbSetOptions(db_handle, &options) == ENT_DBS_BAD_PARAMS,
                   "ENT_DbSetOptions should reject an unknown option kind") != 0)
    {
        goto CLEANUP;
    }
    options.kind = ENT_DB_OPTION_SQLITE_E;
    sqlite.fields = ENT_DB_SQLITE_OPT_JOURNAL_MODE;
    sqlite.journalMode = 99;
    if(expect_true(ENT_DbSetOptions(db_handle, &options) == ENT_DBS_BAD_PARAMS,
                   "ENT_DbSetOptions should reject an invalid journal mode") != 0)
    {
        goto CLEANUP;
    }
    sqlite.fields = 1u << 31;
    if(expect_true(ENT_DbSetOptions(db_handle, &options) == ENT_DBS_BAD_PARAMS,
                   "ENT_DbSetOptions should reject unknown field bits") != 0)
    {
        goto CLEANUP;
    }
    sqlite.fields = 0;
    if(expect_true(ENT_DbSetOptions(db_handle, &options) == ENT_SYS_NORMAL,
                   "ENT_DbSetOptions should accept an empty field mask") != 0)
    {
        goto CLEANUP;
    }
    if(expect_true(ENT_DbSetOptions(db_handle, NULL) == ENT_DBS_BAD_ARGUMENT,
                   "ENT_DbSetOptions should reject a NULL options pointer") != 0 ||
       expect_true(ENT_DbSetOptions(NULL, &options) == ENT_DBS_BAD_ARGUMENT,
                   "ENT_DbSetOptions should reject a NULL handle") != 0)
    {
        goto CLEANUP;
    }

    if(expect_true(ENT_DbBegin(db_handle, ENT_DB_TXN_IMMEDIATE_E) == ENT_SYS_NORMAL,
                   "transaction setup for options test should succeed") != 0)
    {
        goto CLEANUP;
    }
    sqlite.fields = ENT_DB_SQLITE_OPT_JOURNAL_MODE;
    sqlite.journalMode = ENT_DB_SQLITE_JOURNAL_WAL_E;
    if(expect_true(ENT_DbSetOptions(db_handle, &options) == ENT_DBS_IN_USE,
                   "ENT_DbSetOptions should reject a live transaction") != 0 ||
       expect_true(ENT_DbRollback(db_handle) == ENT_SYS_NORMAL,
                   "transaction cleanup for options test should succeed") != 0)
    {
        goto CLEANUP;
    }
    rc = 0;

CLEANUP:
    if(db_handle != NULL)
    {
        ENT_DbCloseHandle(&db_handle);
    }
    ENT_DbClose();
    cleanup_temp_db_path(db_path);
    return rc;
#endif
}

int main(void)
{
    if(test_db_init_handle_rejects_uninitialized_service() != 0)
    {
        return 1;
    }

    if(test_db_init_handle_rejects_nonnull_without_dereference() != 0)
    {
        return 1;
    }

    if(test_db_api_rejects_null_handles() != 0)
    {
        return 1;
    }

    if(test_db_close_rejects_live_handles() != 0)
    {
        return 1;
    }

    if(test_db_handle_lock_cycles() != 0)
    {
        return 1;
    }

    if(test_sqlite_close_busy_preserves_handle_for_retry() != 0)
    {
        return 1;
    }

    if(test_db_close_rollback_failure_preserves_transaction() != 0)
    {
        return 1;
    }

    if(test_db_close_sync_failure_preserves_handle() != 0)
    {
        return 1;
    }

    if(test_db_close_handle_waits_for_active_read() != 0)
    {
        return 1;
    }

    if(test_db_reinit_rejects_active_read() != 0)
    {
        return 1;
    }

    if(test_sqlite_open_rejects_missing_database_path() != 0)
    {
        return 1;
    }

    if(test_sqlite_open_is_idempotent() != 0)
    {
        return 1;
    }

    if(test_sqlite_write_and_read_roundtrip() != 0)
    {
        return 1;
    }

    if(test_sqlite_write_rejects_invalid_sql() != 0)
    {
        return 1;
    }

    if(test_sqlite_read_rejects_callback_without_user_data() != 0)
    {
        return 1;
    }

    if(test_sqlite_result_text_conversion_failure() != 0)
    {
        return 1;
    }

    if(test_sqlite_transaction_commit_and_rollback() != 0)
    {
        return 1;
    }

    if(test_sqlite_transaction_close_rolls_back() != 0)
    {
        return 1;
    }

    if(test_db_reinit_rejects_active_transaction() != 0)
    {
        return 1;
    }

    if(test_sqlite_options_apply_and_validate() != 0)
    {
        return 1;
    }

    if(test_pgsql_handle_lifecycle() != 0)
    {
        return 1;
    }

#if ENT_ENABLE_PGSQL
    if(test_pgsql_roundtrip_if_configured() != 0)
    {
        return 1;
    }
#endif

    return 0;
}

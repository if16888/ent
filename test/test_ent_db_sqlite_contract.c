#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#include "ent_db.h"
#include "ent_msg.h"

typedef struct
{
    int calls;
    long long rows;
    int columns;
    int emptyMatrices;
} WRITE_CAPTURE;

typedef struct
{
    int calls;
    int valid;
} READ_CAPTURE;

static void capture_write(char** fields, char** rows, long long count,
                          int columns, void* data)
{
    WRITE_CAPTURE* got = (WRITE_CAPTURE*)data;
    got->calls++;
    got->rows = count;
    got->columns = columns;
    got->emptyMatrices = fields == NULL && rows == NULL;
}

static int write_expect(DB_HANDLE db, const char* sql, const ENT_DB_PARAM* params,
                        size_t count, long long affected)
{
    WRITE_CAPTURE got = {0, 0, 0, 0};
    MSG_ID_T sts = ENT_DbWriteParams(db, sql, params, count, capture_write, &got);
    if(sts != ENT_SYS_NORMAL || got.calls != 1 || got.rows != affected ||
       got.columns != 0 || !got.emptyMatrices)
    {
        fprintf(stderr, "SQLite statement callback failed: %s (status=%d calls=%d rows=%lld expected=%lld)\n",
                sql, sts, got.calls, got.rows, affected);
        return 0;
    }
    return 1;
}

static ENT_DB_PARAM param_int(int value)
{
    ENT_DB_PARAM p = {0};
    p.type = ENT_DB_PARAM_INT_E;
    p.value.i32 = value;
    return p;
}

static ENT_DB_PARAM param_text(const char* value)
{
    ENT_DB_PARAM p = {0};
    p.type = ENT_DB_PARAM_TEXT_E;
    p.value.text = value;
    return p;
}

static ENT_DB_PARAM param_null(void)
{
    ENT_DB_PARAM p = {0};
    p.type = ENT_DB_PARAM_NULL_E;
    return p;
}

static ENT_DB_PARAM param_blob(const void* data, size_t size)
{
    ENT_DB_PARAM p = {0};
    p.type = ENT_DB_PARAM_BLOB_E;
    p.value.blob.data = data;
    p.value.blob.size = size;
    return p;
}

static int same_text(const char* value, const char* expected)
{
    return value != NULL && strcmp(value, expected) == 0;
}

static void capture_items(char** fields, char** rows, long long count,
                          int columns, void* data)
{
    READ_CAPTURE* got = (READ_CAPTURE*)data;
    got->calls++;
    got->valid = fields != NULL && rows != NULL && count == 2 && columns == 2 &&
        same_text(fields[0], "id") && same_text(fields[1], "val") &&
        same_text(rows[0], "1") && same_text(rows[1], "committed") &&
        same_text(rows[2], "2") && same_text(rows[3], "beta");
}

static void capture_null(char** fields, char** rows, long long count,
                         int columns, void* data)
{
    READ_CAPTURE* got = (READ_CAPTURE*)data;
    got->calls++;
    got->valid = fields != NULL && rows != NULL && count == 1 && columns == 3 &&
        same_text(fields[0], "null_value") && same_text(fields[1], "empty_value") &&
        same_text(fields[2], "text_value") && rows[0] == NULL &&
        same_text(rows[1], "") && same_text(rows[2], "alpha");
}

typedef struct
{
    int calls;
    int valid;
    const char* type;
    const char* bytes;
    const char* hex;
} BLOB_CAPTURE;

static void capture_blob(char** fields, char** rows, long long count,
                         int columns, void* data)
{
    BLOB_CAPTURE* got = (BLOB_CAPTURE*)data;
    got->calls++;
    got->valid = fields != NULL && rows != NULL && count == 1 && columns == 3 &&
        same_text(fields[0], "value_type") && same_text(fields[1], "value_bytes") &&
        same_text(fields[2], "value_hex") && same_text(rows[0], got->type) &&
        (got->bytes == NULL ? rows[1] == NULL : same_text(rows[1], got->bytes)) &&
        same_text(rows[2], got->hex);
}

static int read_blob_expect(DB_HANDLE db, const char* sql, const ENT_DB_PARAM* param,
                            const char* type, const char* bytes, const char* hex)
{
    BLOB_CAPTURE got = {0, 0, type, bytes, hex};
    MSG_ID_T sts = ENT_DbReadParams(db, sql, param, 1, capture_blob, &got);
    if(sts != ENT_SYS_NORMAL || got.calls != 1 || !got.valid)
    {
        fprintf(stderr, "SQLite BLOB read failed: %s (status=%d calls=%d expected=%s)\n",
                sql, sts, got.calls, type);
        return 0;
    }
    return 1;
}

static int test_blob_params(DB_HANDLE db)
{
    static const unsigned char payload[] = {0x41, 0x00, 0x42};
    static const struct
    {
        const char* type;
        const char* bytes;
        const char* hex;
    } expected[] = {
        {"blob", "0", ""},
        {"blob", "0", ""},
        {"blob", "3", "410042"},
        {"null", NULL, ""}
    };
    static const char storedSql[] =
        "SELECT typeof(val) AS value_type, length(val) AS value_bytes, "
        "hex(val) AS value_hex FROM blob_items WHERE id=?";
    static const char directSql[] =
        "SELECT typeof(?1) AS value_type, length(?1) AS value_bytes, "
        "hex(?1) AS value_hex";
    ENT_DB_PARAM values[4];
    ENT_DB_PARAM params[2];
    size_t i;

    values[0] = param_blob(NULL, 0);
    values[1] = param_blob(payload, 0);
    values[2] = param_blob(payload, sizeof(payload));
    values[3] = param_null();

    if(!write_expect(db, "CREATE TABLE blob_items(id INTEGER PRIMARY KEY, val BLOB)",
                     NULL, 0, 0))
        return 0;

    for(i = 0; i < sizeof(expected) / sizeof(expected[0]); i++)
    {
        params[0] = param_int((int)i + 1);
        params[1] = values[i];
        if(!write_expect(db, "INSERT INTO blob_items(id,val) VALUES (?,?)", params, 2, 1))
            return 0;
    }
    for(i = 0; i < sizeof(expected) / sizeof(expected[0]); i++)
    {
        params[0] = param_int((int)i + 1);
        if(!read_blob_expect(db, storedSql, &params[0],
                             expected[i].type, expected[i].bytes, expected[i].hex) ||
           !read_blob_expect(db, directSql, &values[i],
                             expected[i].type, expected[i].bytes, expected[i].hex))
        {
            fprintf(stderr, "SQLite BLOB parameter case %zu failed\n", i + 1);
            return 0;
        }
    }
    puts("SQLite offline BLOB parameter types, lengths, payloads and SQL NULL: PASS");
    return 1;
}

static int test_counts_and_transactions(void)
{
    DB_HANDLE db = NULL;
    ENT_DB_PARAM params[2];
    READ_CAPTURE items = {0, 0};
    READ_CAPTURE nulls = {0, 0};
    int status = EXIT_FAILURE;

    if(ENT_DbInit() != ENT_SYS_NORMAL)
        return EXIT_FAILURE;
    if(ENT_DbInitHandle(&db, SQLITE_TYPE, NULL, ":memory:", NULL, NULL, 0) != ENT_SYS_NORMAL ||
       ENT_DbOpen(db) != ENT_SYS_NORMAL)
        goto CLEANUP;

    if(!write_expect(db, "CREATE TABLE items(id INTEGER PRIMARY KEY, val TEXT)", NULL, 0, 0))
        goto CLEANUP;
    params[0] = param_int(1);
    params[1] = param_text("alpha");
    if(!write_expect(db, "INSERT INTO items(id,val) VALUES (?,?)", params, 2, 1) ||
       !write_expect(db, "CREATE INDEX idx_items_val ON items(val)", NULL, 0, 0))
        goto CLEANUP;

    params[0] = param_int(2);
    params[1] = param_text("beta");
    if(!write_expect(db, "INSERT INTO items(id,val) VALUES (?,?)", params, 2, 1) ||
       !write_expect(db, "BEGIN", NULL, 0, 0))
        goto CLEANUP;
    params[0] = param_text("committed");
    params[1] = param_int(1);
    if(!write_expect(db, "UPDATE items SET val=? WHERE id=?", params, 2, 1) ||
       !write_expect(db, "COMMIT", NULL, 0, 0) ||
       !write_expect(db, "BEGIN", NULL, 0, 0))
        goto CLEANUP;

    params[0] = param_text("rolledback");
    if(!write_expect(db, "UPDATE items SET val=?", params, 1, 2) ||
       !write_expect(db, "ROLLBACK", NULL, 0, 0))
        goto CLEANUP;

    params[0] = param_text("unused");
    params[1] = param_int(404);
    if(!write_expect(db, "UPDATE items SET val=? WHERE id=?", params, 2, 0))
        goto CLEANUP;

    if(ENT_DbReadParams(db, "SELECT id,val FROM items ORDER BY id", NULL, 0,
                        capture_items, &items) != ENT_SYS_NORMAL ||
       items.calls != 1 || !items.valid)
    {
        fprintf(stderr, "SQLite committed/rolled-back values failed readback\n");
        goto CLEANUP;
    }
    if(ENT_DbReadParams(db, "SELECT NULL AS null_value, '' AS empty_value, 'alpha' AS text_value",
                        NULL, 0, capture_null, &nulls) != ENT_SYS_NORMAL ||
       nulls.calls != 1 || !nulls.valid)
    {
        fprintf(stderr, "SQLite NULL/empty/text callback result failed\n");
        goto CLEANUP;
    }
    if(!test_blob_params(db)) goto CLEANUP;

    status = EXIT_SUCCESS;
CLEANUP:
    if(db != NULL && (ENT_DbCloseHandle(&db) != ENT_SYS_NORMAL || db != NULL))
        status = EXIT_FAILURE;
    if(ENT_DbClose() != ENT_SYS_NORMAL)
        status = EXIT_FAILURE;
    if(status == EXIT_SUCCESS)
        puts("SQLite offline statement counts, transaction readback and NULL/empty/text: PASS");
    return status;
}

typedef struct
{
#ifdef _WIN32
    WCHAR nativePath[MAX_PATH];
    char path[4 * MAX_PATH];
#else
    char path[512];
#endif
} TEMP_DB_FILE;

static int create_temp_db(TEMP_DB_FILE* file)
{
#ifdef _WIN32
    WCHAR dir[MAX_PATH];
    DWORD len = GetTempPathW(MAX_PATH, dir);
    if(len == 0 || len >= MAX_PATH)
        return 0;
    if(GetTempFileNameW(dir, L"eds", 0, file->nativePath) == 0)
        return 0;
    if(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, file->nativePath, -1,
                           file->path, (int)sizeof(file->path), NULL, NULL) == 0)
    {
        DeleteFileW(file->nativePath);
        return 0;
    }
#else
    static const char pattern[] = "/tmp/ent_sqlite_stmt_XXXXXX";
    int fd;
    memcpy(file->path, pattern, sizeof(pattern));
    fd = mkstemp(file->path);
    if(fd < 0) return 0;
    if(close(fd) != 0)
    {
        remove(file->path);
        return 0;
    }
#endif
    return 1;
}

static int remove_temp_db(const TEMP_DB_FILE* file)
{
#ifdef _WIN32
    return DeleteFileW(file->nativePath) != 0;
#else
    return remove(file->path) == 0;
#endif
}

static int test_single_statement_file(void)
{
    static const char* queries[] = {
        "SELECT note AS null_value, val AS empty_value, ? AS text_value FROM items WHERE id=?",
        "SELECT note AS null_value, val AS empty_value, ? AS text_value FROM items WHERE id=?;",
        "SELECT note AS null_value, val AS empty_value, ? AS text_value FROM items WHERE id=?; \t\r\n",
        "SELECT note AS null_value, val AS empty_value, ? AS text_value FROM items WHERE id=?; -- read item\n",
        "SELECT note AS null_value, val AS empty_value, ? AS text_value FROM items WHERE id=?; /* read item */ \n"
    };
    TEMP_DB_FILE file = {0};
    DB_HANDLE db = NULL;
    ENT_DB_PARAM params[3];
    size_t i;
    int serviceOpen = 0;
    int status = EXIT_FAILURE;

    if(!create_temp_db(&file))
    {
        fprintf(stderr, "cannot create temporary SQLite contract file\n");
        return EXIT_FAILURE;
    }
    if(ENT_DbInit() != ENT_SYS_NORMAL) goto CLEANUP;
    serviceOpen = 1;
    if(ENT_DbInitHandle(&db, SQLITE_TYPE, NULL, file.path, NULL, NULL, 0) != ENT_SYS_NORMAL ||
       ENT_DbOpen(db) != ENT_SYS_NORMAL)
        goto CLEANUP;

    if(!write_expect(db, "CREATE TABLE items(id INTEGER PRIMARY KEY, val TEXT, note TEXT); \n",
                     NULL, 0, 0))
        goto CLEANUP;
    params[0] = param_int(7);
    params[1] = param_text("alpha");
    params[2] = param_null();
    if(!write_expect(db, "INSERT INTO items(id,val,note) VALUES (?,?,?); /* new item */",
                     params, 3, 1))
        goto CLEANUP;
    params[0] = param_text("");
    params[1] = param_int(7);
    if(!write_expect(db, "UPDATE items SET val=? WHERE id=? -- update label\n", params, 2, 1))
        goto CLEANUP;

    params[0] = param_text("alpha");
    params[1] = param_int(7);
    for(i = 0; i < sizeof(queries) / sizeof(queries[0]); i++)
    {
        READ_CAPTURE got = {0, 0};
        if(ENT_DbReadParams(db, queries[i], params, 2, capture_null, &got) != ENT_SYS_NORMAL ||
           got.calls != 1 || !got.valid)
        {
            fprintf(stderr, "SQLite normal single-statement read variant %zu failed\n", i + 1);
            goto CLEANUP;
        }
    }

    status = EXIT_SUCCESS;
CLEANUP:
    if(db != NULL && (ENT_DbCloseHandle(&db) != ENT_SYS_NORMAL || db != NULL))
        status = EXIT_FAILURE;
    if(serviceOpen && ENT_DbClose() != ENT_SYS_NORMAL)
        status = EXIT_FAILURE;
    if(db == NULL && !remove_temp_db(&file))
    {
        fprintf(stderr, "cannot remove temporary SQLite contract file\n");
        status = EXIT_FAILURE;
    }
    if(status == EXIT_SUCCESS)
        puts("SQLite single-statement file, five normal read variants and bound results: PASS");
    return status;
}

int main(void)
{
    if(test_counts_and_transactions() != EXIT_SUCCESS) return EXIT_FAILURE;
    return test_single_statement_file();
}

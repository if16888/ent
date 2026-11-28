#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

int main(void)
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ent_db.h"
#include "ent_msg.h"
#include "ient_runtime.h"

ENT_CTX gEntCtx;

MSG_ID_T ENT_LogError(ENT_LOG logHandle, const char* format, ...)
{
    (void)logHandle;
    (void)format;
    return ENT_SYS_NORMAL;
}

MSG_ID_T ENT_LogWarn(ENT_LOG logHandle, const char* format, ...)
{
    (void)logHandle;
    (void)format;
    return ENT_SYS_NORMAL;
}

MSG_ID_T ENT_LogPrint(ENT_LOG logHandle, const char* format, ...)
{
    (void)logHandle;
    (void)format;
    return ENT_SYS_NORMAL;
}

typedef struct
{
    int calls;
    int valid;
    long long rowCount;
    int columnCount;
    const char* const* fields;
    const char* const* cells;
} READ_CAPTURE;

static void capture_read(char** fields, char** rows, long long count,
                         int columns, void* data)
{
    READ_CAPTURE* got = (READ_CAPTURE*)data;
    size_t i;

    got->calls++;
    got->valid = 0;
    if(fields == NULL || rows == NULL || count != got->rowCount ||
       columns != got->columnCount)
    {
        return;
    }
    for(i = 0; i < (size_t)columns; i++)
    {
        if(fields[i] == NULL || strcmp(fields[i], got->fields[i]) != 0)
        {
            return;
        }
    }
    for(i = 0; i < (size_t)count * (size_t)columns; i++)
    {
        if(rows[i] == NULL || strcmp(rows[i], got->cells[i]) != 0)
        {
            return;
        }
    }
    got->valid = 1;
}

static int read_expect(DB_HANDLE db, const char* sql, int maxId,
                       long long count, int columns,
                       const char* const* fields, const char* const* cells)
{
    ENT_DB_PARAM param = {0};
    READ_CAPTURE got = {0, 0, count, columns, fields, cells};
    MSG_ID_T sts;

    param.type = ENT_DB_PARAM_INT_E;
    param.value.i32 = maxId;
    sts = ENT_DbReadParams(db, sql, &param, 1, capture_read, &got);
    if(sts != ENT_SYS_NORMAL || got.calls != 1 || !got.valid)
    {
        fprintf(stderr,
                "SQLite %lld x %d read failed (status=%d calls=%d valid=%d)\n",
                count, columns, (int)sts, got.calls, got.valid);
        return 0;
    }
    return 1;
}

int main(void)
{
    static const char* const smallFields[] = {
        "id", "name", "qty", "category", "price", "unit"
    };
    static const char* const smallCells[] = {
        "1", "pen", "2", "office", "3", "each",
        "2", "book", "1", "office", "7", "each"
    };
    static const char* const listFields[] = {"id", "name", "qty"};
    static const char* const listCells[] = {
        "1", "pen", "2", "2", "book", "1", "3", "cup", "3",
        "4", "lamp", "1", "5", "chair", "2", "6", "paper", "5",
        "7", "ruler", "4", "8", "folder", "2", "9", "bag", "1"
    };
    DB_HANDLE db = NULL;
    int status = EXIT_FAILURE;
    int smallOk;
    int listOk;

    if(ENT_DbInit() != ENT_SYS_NORMAL)
    {
        fprintf(stderr, "SQLite fixture service initialization failed\n");
        return EXIT_FAILURE;
    }
    if(ENT_DbInitHandle(&db, SQLITE_TYPE, NULL, ":memory:", NULL, NULL, 0) != ENT_SYS_NORMAL ||
       ENT_DbOpen(db) != ENT_SYS_NORMAL)
    {
        fprintf(stderr, "SQLite fixture open failed\n");
        goto CLEANUP;
    }

    smallOk = read_expect(db,
                          "WITH items(id,name,qty,category,price,unit) AS (VALUES "
                          "(1,'pen',2,'office',3,'each'),(2,'book',1,'office',7,'each')) "
                          "SELECT id,name,qty,category,price,unit FROM items WHERE id<=? ORDER BY id",
                          2, 2, 6, smallFields, smallCells);
    listOk = read_expect(db,
                         "WITH items(id,name,qty) AS (VALUES "
                         "(1,'pen',2),(2,'book',1),(3,'cup',3),(4,'lamp',1),(5,'chair',2),"
                         "(6,'paper',5),(7,'ruler',4),(8,'folder',2),(9,'bag',1)) "
                         "SELECT id,name,qty FROM items WHERE id<=? ORDER BY id",
                         9, 9, 3, listFields, listCells);
    if(smallOk && listOk)
    {
        status = EXIT_SUCCESS;
    }

CLEANUP:
    if(db != NULL && (ENT_DbCloseHandle(&db) != ENT_SYS_NORMAL || db != NULL))
    {
        fprintf(stderr, "SQLite fixture handle close failed\n");
        status = EXIT_FAILURE;
    }
    if(ENT_DbClose() != ENT_SYS_NORMAL)
    {
        fprintf(stderr, "SQLite fixture service close failed\n");
        status = EXIT_FAILURE;
    }
    if(status == EXIT_SUCCESS)
    {
        puts("SQLite ordinary 2 x 6 and 9 x 3 result cells: PASS");
    }
    return status;
}

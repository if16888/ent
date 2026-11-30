#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ient_db.h"
#include "ent_msg.h"

/* Linked against the actual binder and collector in a test-only build. No connection. */
MSG_ID_T iENT_DbPgSQLTestBindParam(const ENT_DB_PARAM* param,
                                  char** value,
                                  char** storage,
                                  int* length,
                                  int* format);
MSG_ID_T iENT_DbPgSQLTestRows(PGresult* res, SqlResultCB userCb, void* userData);

typedef struct
{
    int calls;
    int valid;
} RESULT_CAPTURE;

static void capture(char** fields, char** rows, long long count, int columns, void* data)
{
    RESULT_CAPTURE* got = (RESULT_CAPTURE*)data;
    got->calls++;
    got->valid = fields != NULL && rows != NULL && count == 1 && columns == 3 &&
        fields[0] != NULL && strcmp(fields[0], "null_value") == 0 &&
        fields[1] != NULL && strcmp(fields[1], "empty_value") == 0 &&
        fields[2] != NULL && strcmp(fields[2], "text_value") == 0 &&
        rows[0] == NULL && rows[1] != NULL && rows[1][0] == '\0' &&
        rows[2] != NULL && strcmp(rows[2], "alpha") == 0;
}

static int test_blob_params(void)
{
    static const unsigned char payload[] = {0x41, 0x00, 0x42};
    ENT_DB_PARAM params[4] = {0};
    size_t i;

    params[0].type = ENT_DB_PARAM_BLOB_E;
    params[0].value.blob.data = NULL;
    params[0].value.blob.size = 0;
    params[1] = params[0];
    params[1].value.blob.data = payload;
    params[2] = params[1];
    params[2].value.blob.size = sizeof(payload);
    params[3].type = ENT_DB_PARAM_NULL_E;

    for(i = 0; i < sizeof(params) / sizeof(params[0]); i++)
    {
        char* value = NULL;
        char* storage = NULL;
        int length = -1;
        int format = -1;
        MSG_ID_T status = iENT_DbPgSQLTestBindParam(&params[i], &value, &storage, &length, &format);
        if(status != ENT_SYS_NORMAL || storage != NULL ||
           (i < 3 && (value == NULL || length != (int)params[i].value.blob.size || format != 1)) ||
           (i == 2 && ((const void*)value != payload || memcmp(value, payload, sizeof(payload)) != 0)) ||
           (i == 3 && (value != NULL || length != 0 || format != 0)))
        {
            fprintf(stderr, "PostgreSQL BLOB parameter case %zu failed (status=%d)\n", i + 1, status);
            free(storage);
            return 0;
        }
    }
    puts("PostgreSQL offline BLOB parameter binding and SQL NULL: PASS");
    return 1;
}

int main(void)
{
    PGresult* res = PQmakeEmptyPGresult(NULL, PGRES_TUPLES_OK);
    PGresAttDesc attrs[3];
    char names[3][16] = {"null_value", "empty_value", "text_value"};
    char empty[] = "";
    char text[] = "alpha";
    RESULT_CAPTURE got = {0, 0};
    int status = EXIT_FAILURE;
    int i;

    if(res == NULL)
        return EXIT_FAILURE;
    memset(attrs, 0, sizeof(attrs));
    for(i = 0; i < 3; ++i)
    {
        attrs[i].name = names[i];
        attrs[i].typid = 25; /* PostgreSQL text. */
        attrs[i].typlen = -1;
        attrs[i].atttypmod = -1;
        attrs[i].format = 0;
    }

    if(PQsetResultAttrs(res, 3, attrs) &&
       PQsetvalue(res, 0, 0, NULL, -1) &&
       PQsetvalue(res, 0, 1, empty, 0) &&
       PQsetvalue(res, 0, 2, text, (int)strlen(text)) &&
       iENT_DbPgSQLTestRows(res, capture, &got) == ENT_SYS_NORMAL &&
       got.calls == 1 && got.valid)
    {
        status = EXIT_SUCCESS;
    }
    PQclear(res);

    if(status == EXIT_SUCCESS)
        puts("PostgreSQL offline NULL/empty/text callback result: PASS");
    else
        fprintf(stderr, "PostgreSQL offline NULL/empty/text callback result failed\n");
    return status == EXIT_SUCCESS && test_blob_params() ? EXIT_SUCCESS : EXIT_FAILURE;
}

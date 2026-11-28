/* Isolated Linux baseline diagnostic; reuse the calibrated synthetic file
 * reader and clocks. Never part of production library or formal benchmark. */
#define main perf_benchmark_main
#include "perf_ent_log.c"
#undef main
#include "ient_log.h"

#define BACKLOG 4097
static unsigned long long sFlushCalls;

int __real_fflush(FILE* fp);
int __wrap_fflush(FILE* fp)
{
    int rc = __real_fflush(fp);
    if(fp != NULL && fp != stdout && fp != stderr)
        ++sFlushCalls;
    return rc;
}

typedef struct
{
    ENT_LOG log;
    MSG_ID_T result;
    long long begin, end;
} DIAG_CLOSE;

static void* close_main(void* data)
{
    DIAG_CLOSE* c = data;
    c->begin = now_ns();
    c->result = ENT_LogCloseHandle(c->log);
    c->end = now_ns();
    return NULL;
}

static int pause_ms(void)
{
    struct timespec ts = {0, 1000000L};
    while(nanosleep(&ts, &ts) != 0)
        if(errno != EINTR)
            return -1;
    return 0;
}

static int wait_stop(ENT_LOG_CTX_INTERNAL* log)
{
    long long begin = now_ns();
    for(;;)
    {
        bool stopped;
        pthread_mutex_lock(&log->cs);
        stopped = log->bufferThreadStop;
        pthread_mutex_unlock(&log->cs);
        if(stopped)
            return 0;
        {
            long long now = now_ns();
            if(begin < 0 || now < begin || now - begin > 5000000000LL)
                return -1;
        }
        if(pause_ms() != 0)
            return -1;
    }
}

static int wait_empty(ENT_LOG log)
{
    long long begin = now_ns();
    for(;;)
    {
        ENT_LOG_BUFFER_STATS_T s;
        if(ENT_LogGetBufferStats(log, &s) != ENT_SYS_NORMAL)
            return -1;
        if(s.queuedBytes == 0)
            return 0;
        {
            long long now = now_ns();
            if(begin < 0 || now < begin || now - begin > 5000000000LL)
                return -1;
        }
        if(pause_ms() != 0)
            return -1;
    }
}

int main(int argc, char** argv)
{
    char dir[512], fill[64];
    PERF_CALL* calls = NULL;
    PERF_VERIFY check = {0};
    PERF_TIME release = {0}, end = {0};
    ENT_LOG log = NULL;
    ENT_LOG_CTX_INTERNAL* privateLog;
    ENT_LOG_LEV_E level = LOG_LEV_INFO_E;
    ENT_LOG_BUFFER_STATS_T before;
    DIAG_CLOSE close = {0};
    pthread_t thread;
    bool buffered = true;
    int batch = 256, interval = 0, retention = 0;
    size_t limit = PERF_QUEUE_BYTES;
    int fillLen = 64 - PERF_HEADER_BYTES - 1;
    int closing, okay = 1;
    if(argc != 2 || (strcmp(argv[1], "closing") && strcmp(argv[1], "active")))
        return EXIT_FAILURE;
    closing = strcmp(argv[1], "closing") == 0;
    calls = calloc(BACKLOG, sizeof(*calls));
    memset(fill, 'x', (size_t)fillLen);
    fill[fillLen] = '\0';
    if(!calls || make_dir(dir, sizeof(dir)) != 0)
        return EXIT_FAILURE;
    if(ENT_LogInit() != ENT_SYS_NORMAL ||
       ENT_LogInitHandle(&log, PERF_MODULE, dir) != ENT_SYS_NORMAL ||
       ENT_LogSetOption(log, ENT_LOG_LEVEL_E, &level) != ENT_SYS_NORMAL ||
       ENT_LogSetOption(log, ENT_LOG_MAX_E, &retention) != ENT_SYS_NORMAL ||
       ENT_LogSetOption(log, ENT_LOG_BUFFER_LIMIT_E, &limit) != ENT_SYS_NORMAL ||
       ENT_LogSetOption(log, ENT_LOG_FLUSH_BATCH_E, &batch) != ENT_SYS_NORMAL ||
       ENT_LogSetOption(log, ENT_LOG_FLUSH_INTERVAL_E, &interval) != ENT_SYS_NORMAL ||
       ENT_LogSetOption(log, ENT_LOG_BUFFER_E, &buffered) != ENT_SYS_NORMAL)
        return EXIT_FAILURE;
    privateLog = (ENT_LOG_CTX_INTERNAL*)log;
    iENT_LogIoLock(privateLog);
    /* Normal producer path, no I/O performed until release. */
    for(int i = 0; i < BACKLOG; ++i)
    {
        MSG_ID_T sts = ENT_LogPrint(log, PERF_MARK "%02u:%08u:%s\n", 0u, (unsigned int)i, fill);
        if(sts != ENT_SYS_NORMAL)
        {
            fprintf(stderr, "diagnostic submit failed at %d (%d)\n", i, sts);
            okay = 0;
            break;
        }
        calls[i].outcome = PERF_ACCEPTED;
    }
    if(!okay || ENT_LogGetBufferStats(log, &before) != ENT_SYS_NORMAL ||
       before.rejectedMessages != 0 || before.queuedBytes == 0)
    {
        iENT_LogIoUnlock(privateLog);
        (void)ENT_LogCloseHandle(log);
        (void)ENT_LogClose();
        return EXIT_FAILURE;
    }
    close.log = log;
    if(closing)
    {
        if(pthread_create(&thread, NULL, close_main, &close) != 0)
        {
            iENT_LogIoUnlock(privateLog);
            (void)ENT_LogCloseHandle(log);
            (void)ENT_LogClose();
            return EXIT_FAILURE;
        }
        if(wait_stop(privateLog) != 0)
            okay = 0;
        if(measure(&release) != 0)
            okay = 0;
        iENT_LogIoUnlock(privateLog);
        if(pthread_join(thread, NULL) != 0)
            return EXIT_FAILURE;
    }
    else
    {
        if(measure(&release) != 0)
            okay = 0;
        iENT_LogIoUnlock(privateLog);
        if(wait_empty(log) != 0)
            okay = 0;
        (void)close_main(&close);
    }
    if(close.result != ENT_SYS_NORMAL || ENT_LogClose() != ENT_SYS_NORMAL ||
       measure(&end) != 0 || !okay || end.wall <= release.wall ||
       end.cpu < release.cpu || close.end < close.begin)
        return EXIT_FAILURE;
    check.calls = calls;
    check.fill = fill;
    check.workers = 1;
    check.perWorker = BACKLOG;
    check.body = 64;
    if(verify_records(dir, &check, BACKLOG, BACKLOG) != 0)
        return EXIT_FAILURE;
    printf("flush_diagnostic mode=%s accepted=%d written=%d queued_bytes=%llu explicit_fflush=%llu "
           "release_through_close_ns=%lld release_cpu_ns=%lld owner_close_ns=%lld\n",
           argv[1], BACKLOG, check.written, (unsigned long long)before.queuedBytes,
           sFlushCalls, end.wall - release.wall, end.cpu - release.cpu, close.end - close.begin);
    if(scan_dir(dir, NULL) != 0 || drop_dir(dir) != 0)
        return EXIT_FAILURE;
    free(calls);
    return EXIT_SUCCESS;
}

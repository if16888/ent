#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <pthread.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

#include "ient_comm.h"
#include "ient_runtime.h"
#include "ent_log.h"
#include "ent_utility.h"

/* Observational benchmark: only fresh, synthetic local log files. */
ENT_CTX gEntCtx;

#define PERF_MARK "perf record "
#define PERF_MODULE "PerfLog"
#define PERF_MAX_BODY 2048
#define PERF_MAX_WORKERS 16
#define PERF_MAX_RECORDS 100000
#define PERF_QUEUE_BYTES (64u * 1024u * 1024u)
#define PERF_FLUSH_BATCH 256
#define PERF_HEADER_BYTES ((int)(sizeof(PERF_MARK) - 1) + 12)

typedef enum
{
    PERF_UNUSED = 0,
    PERF_ACCEPTED,
    PERF_REJECTED,
    PERF_ERROR
} PERF_OUTCOME;

typedef enum
{
    PERF_ANY,
    PERF_ALL_ACCEPT,
    PERF_ALL_REJECT
} PERF_EXPECT;

typedef struct
{
    long long ns;
    PERF_OUTCOME outcome;
    MSG_ID_T sts;
    bool seen;
} PERF_CALL;

typedef struct
{
    UTL_LOCK lock;
    UTL_CV cv;
    int ready;
    bool go;
} PERF_GATE;

typedef struct
{
    ENT_LOG logHandle;
    PERF_GATE* gate;
    PERF_CALL* calls;
    const char* fill;
    int records;
    unsigned int id;
    bool clockFailed;
#ifdef _WIN32
    HANDLE thread;
#else
    pthread_t thread;
#endif
} PERF_WORKER;

typedef struct
{
    long long wall;
    long long cpu;
} PERF_TIME;

typedef struct
{
    PERF_CALL* calls;
    const char* fill;
    int workers;
    int perWorker;
    int body;
    int written;
    int files;
} PERF_VERIFY;

/* Benchmark-only partial-launch injection. */
static int sFailThreadCreateAt = -1;
static int sJoinedWorkers;
static bool sPartialVerified;
#ifdef _WIN32
static LARGE_INTEGER sFrequency;
static LARGE_INTEGER sCounterOrigin;
#endif

static long long now_ns(void)
{
#ifdef _WIN32
    LARGE_INTEGER value;
    long double ns;
    if(!QueryPerformanceCounter(&value) || value.QuadPart < sCounterOrigin.QuadPart)
        return -1;
    ns = (long double)(value.QuadPart - sCounterOrigin.QuadPart) * 1000000000.0L /
         (long double)sFrequency.QuadPart;
    return ns < (long double)LLONG_MAX ? (long long)ns : -1;
#else
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return -1;
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
#endif
}

static long long cpu_ns(void)
{
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    ULARGE_INTEGER k, u;
    if(!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
        return -1;
    k.LowPart = kernel.dwLowDateTime;
    k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime;
    u.HighPart = user.dwHighDateTime;
    if(k.QuadPart > (unsigned long long)LLONG_MAX / 100 ||
       u.QuadPart > (unsigned long long)LLONG_MAX / 100 - k.QuadPart)
        return -1;
    return (long long)(k.QuadPart + u.QuadPart) * 100LL;
#elif defined(CLOCK_PROCESS_CPUTIME_ID)
    struct timespec ts;
    if(clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0)
        return -1;
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
#else
    struct rusage usage;
    if(getrusage(RUSAGE_SELF, &usage) != 0)
        return -1;
    return ((long long)usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) * 1000000000LL +
           ((long long)usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) * 1000LL;
#endif
}

static int measure(PERF_TIME* t)
{
    t->wall = now_ns();
    t->cpu = cpu_ns();
    return t->wall >= 0 && t->cpu >= 0 ? 0 : -1;
}

static int make_dir(char* path, size_t len)
{
#ifdef _WIN32
    char root[MAX_PATH];
    DWORD n = GetTempPathA((DWORD)sizeof(root), root);
    if(n == 0 || n >= sizeof(root))
        return -1;
    for(unsigned int i = 0; i < 100; ++i)
    {
        int written = snprintf(path, len, "%sperf_ent_log_%lu_%lu_%u", root,
                               (unsigned long)GetCurrentProcessId(),
                               (unsigned long)GetTickCount(), i);
        if(written < 0 || (size_t)written >= len)
            return -1;
        if(CreateDirectoryA(path, NULL))
            return 0;
        if(GetLastError() != ERROR_ALREADY_EXISTS)
            return -1;
    }
    return -1;
#else
    const char* root = getenv("TMPDIR");
    int written;
    if(root == NULL || *root == '\0')
        root = "/tmp";
    written = snprintf(path, len, "%s/perf_ent_log_XXXXXX", root);
    if(written < 0 || (size_t)written >= len)
        return -1;
    return mkdtemp(path) == NULL ? -1 : 0;
#endif
}

static int drop_dir(const char* path)
{
#ifdef _WIN32
    return RemoveDirectoryA(path) ? 0 : -1;
#else
    return rmdir(path);
#endif
}

/* Sync/join failure is terminal for this benchmark process: never free
 * producer contexts or close a handle whose producer may still be running. */
static void sync_check(MSG_ID_T sts)
{
    if(sts != ENT_SYS_NORMAL)
    {
        fprintf(stderr, "perf_ent_log: producer synchronization failed (%d)\n", sts);
        exit(EXIT_FAILURE);
    }
}

#ifdef _WIN32
static DWORD WINAPI worker_main(LPVOID data)
#else
static void* worker_main(void* data)
#endif
{
    PERF_WORKER* w = (PERF_WORKER*)data;
    PERF_GATE* gate = w->gate;

    sync_check(UTL_LockEnter(gate->lock));
    gate->ready++;
    sync_check(UTL_CVWakeAll(gate->cv));
    while(!gate->go)
        sync_check(UTL_CVWaitForever(gate->cv, gate->lock, RW_WRITE_E));
    sync_check(UTL_LockLeave(gate->lock));

    for(int i = 0; i < w->records; ++i)
    {
        PERF_CALL* call = &w->calls[i];
        long long begin = now_ns();
        MSG_ID_T sts;
        long long end;

        if(begin < 0)
        {
            w->clockFailed = true;
            break;
        }
        sts = ENT_LogPrint(w->logHandle, PERF_MARK "%02u:%08u:%s\n",
                           w->id, (unsigned int)i, w->fill);
        end = now_ns();
        call->sts = sts;
        call->outcome = sts == ENT_SYS_NORMAL ? PERF_ACCEPTED :
                        sts == ENT_LOG_QUEUE_FULL ? PERF_REJECTED : PERF_ERROR;
        if(end < begin)
        {
            w->clockFailed = true;
            break;
        }
        call->ns = end - begin;
    }

#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static void join_worker(PERF_WORKER* w)
{
#ifdef _WIN32
    if(WaitForSingleObject(w->thread, INFINITE) != WAIT_OBJECT_0)
#else
    if(pthread_join(w->thread, NULL) != 0)
#endif
    {
        fprintf(stderr, "perf_ent_log: failed to join a started producer\n");
        exit(EXIT_FAILURE);
    }
#ifdef _WIN32
    CloseHandle(w->thread);
#endif
    sJoinedWorkers++;
}

static int digits(const char* s, int n)
{
    int value = 0;
    for(int i = 0; i < n; ++i)
    {
        if(s[i] < '0' || s[i] > '9')
            return -1;
        value = value * 10 + s[i] - '0';
    }
    return value;
}

static int verify_line(PERF_VERIFY* v, const char* line)
{
    const char* body = strstr(line, PERF_MARK);
    const char* id;
    const char* tid;
    int worker, record;
    PERF_CALL* call;

    if(body == NULL || body - line < 2 || strncmp(line, "[Time ", 6) != 0 ||
       strlen(body) != (size_t)v->body || body[v->body - 1] != '\n' ||
       body[-2] != ']' || body[-1] != ' ')
        return -1;
    tid = strstr(line, "] [ INFO] [tid ");
    if(tid == NULL || tid >= body)
        return -1;
    tid += sizeof("] [ INFO] [tid ") - 1;
    while(tid < body - 2 && *tid == ' ')
        ++tid;
    if(tid >= body - 2)
        return -1;
    for(; tid < body - 2; ++tid)
        if(*tid < '0' || *tid > '9')
            return -1;
    id = body + sizeof(PERF_MARK) - 1;
    worker = digits(id, 2);
    record = digits(id + 3, 8);
    if(id[2] != ':' || id[11] != ':' || worker < 0 || worker >= v->workers ||
       record < 0 || record >= v->perWorker ||
       memcmp(body + PERF_HEADER_BYTES, v->fill,
              (size_t)(v->body - PERF_HEADER_BYTES - 1)) != 0)
        return -1;
    call = &v->calls[worker * v->perWorker + record];
    if(call->outcome != PERF_ACCEPTED || call->seen)
    {
        fprintf(stderr, "perf_ent_log: unexpected/duplicate record worker=%d seq=%d status=%d seen=%d\n",
                worker, record, call->sts, (int)call->seen);
        return -1;
    }
    call->seen = true;
    v->written++;
    return 0;
}

/* Only the benchmark's own daily files in its exclusively created directory
 * are opened/deleted. Binary reads prevent text-mode EOF from hiding bytes. */
static int visit_file(const char* dir, const char* name, PERF_VERIFY* v)
{
    char path[1024];
    const size_t prefix = sizeof(PERF_MODULE "_") - 1;
    int n;
    int status = 0;
    if(strlen(name) != prefix + 8 + 4 ||
       strncmp(name, PERF_MODULE "_", prefix) != 0 ||
       digits(name + prefix, 8) < 0 || strcmp(name + prefix + 8, ".log") != 0)
        return -1;
    n = snprintf(path, sizeof(path), "%s%s%s", dir, ENT_FILE_SEP, name);
    if(n < 0 || (size_t)n >= sizeof(path))
        return -1;
    if(v != NULL)
    {
        FILE* fp = fopen(path, "rb");
        char line[PERF_MAX_BODY + 128];
        int lineNo = 0;
        v->files++;
        if(fp == NULL)
            status = -1;
        else
        {
            while(fgets(line, sizeof(line), fp) != NULL)
            {
                lineNo++;
#ifdef _WIN32
                {
                    size_t len = strlen(line);
                    if(len >= 2 && line[len - 2] == '\r' && line[len - 1] == '\n')
                    {
                        line[len - 2] = '\n';
                        line[len - 1] = '\0';
                    }
                }
#endif
                if(verify_line(v, line) != 0)
                {
                    status = -1;
                    break;
                }
            }
            if(ferror(fp))
                status = -1;
            if(fclose(fp) != 0)
                status = -1;
        }
        if(status != 0)
            fprintf(stderr, "perf_ent_log: readback failed file=%s line=%d\n", name, lineNo);
    }
    else if(remove(path) != 0)
        status = -1;
    return status;
}

static int scan_dir(const char* path, PERF_VERIFY* v)
{
    int status = 0;
#ifdef _WIN32
    char pattern[1024];
    WIN32_FIND_DATAA entry;
    HANDLE find;
    int n = snprintf(pattern, sizeof(pattern), "%s%s*", path, ENT_FILE_SEP);
    if(n < 0 || (size_t)n >= sizeof(pattern))
        return -1;
    find = FindFirstFileA(pattern, &entry);
    if(find == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? 0 : -1;
    do
    {
        if(strcmp(entry.cFileName, ".") == 0 || strcmp(entry.cFileName, "..") == 0)
            continue;
        if((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
           visit_file(path, entry.cFileName, v) != 0)
            status = -1;
    } while(FindNextFileA(find, &entry));
    if(GetLastError() != ERROR_NO_MORE_FILES)
        status = -1;
    if(!FindClose(find))
        status = -1;
#else
    DIR* dir = opendir(path);
    struct dirent* entry;
    if(dir == NULL)
        return -1;
    for(;;)
    {
        errno = 0;
        entry = readdir(dir);
        if(entry == NULL)
        {
            if(errno != 0)
                status = -1;
            break;
        }
        if(strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;
        if(visit_file(path, entry->d_name, v) != 0)
            status = -1;
    }
    if(closedir(dir) != 0)
        status = -1;
#endif
    return status;
}

static int verify_records(const char* dir, PERF_VERIFY* v, int records, int accepted)
{
    if(scan_dir(dir, v) != 0)
        return -1;
    if(v->written != accepted)
    {
        fprintf(stderr, "perf_ent_log: expected=%d written=%d\n", accepted, v->written);
        return -1;
    }
    for(int i = 0; i < records; ++i)
        if((v->calls[i].outcome == PERF_ACCEPTED) != v->calls[i].seen)
        {
            fprintf(stderr, "perf_ent_log: missing record worker=%d seq=%d\n",
                    i / v->perWorker, i % v->perWorker);
            return -1;
        }
    return 0;
}

static int cmp_ns(const void* a, const void* b)
{
    long long x = *(const long long*)a, y = *(const long long*)b;
    return (x > y) - (x < y);
}

static long long percentile(const long long* sorted, int n, int p)
{
    return n > 0 ? sorted[(n * p + 99) / 100 - 1] : -1;
}

static bool ok_status(const char* stage, MSG_ID_T sts)
{
    if(sts == ENT_SYS_NORMAL)
        return true;
    fprintf(stderr, "perf_ent_log: %s failed (%d)\n", stage, sts);
    return false;
}

static int run_case(bool buffered, int workers, int body, int records,
                    size_t limit, PERF_EXPECT expect)
{
    char dir[512];
    char fill[PERF_MAX_BODY];
    int fillLen = body - PERF_HEADER_BYTES - 1;
    int perWorker = records / workers;
    PERF_WORKER* w = NULL;
    PERF_CALL* calls = NULL;
    long long* samples = NULL;
    ENT_LOG log = NULL;
    ENT_LOG_LEV_E level = LOG_LEV_INFO_E;
    ENT_LOG_BUFFER_STATS_T stats;
    PERF_GATE gate = {0};
    PERF_TIME begin = {0}, submitted = {0}, end = {0};
    PERF_VERIFY check = {0};
    bool debug = false;
    int retention = 0;
    int batch = PERF_FLUSH_BATCH;
    int interval = 0;
    int started = 0, attempted = 0, accepted = 0, rejected = 0, errors = 0;
    bool dirReady = false, serviceReady = false, closeOk = true;
    bool timingOk = true, launchFailed = false, expectedOk;
    const char* failure = "allocate samples";
    long long closeStart = 0, handleEnd = 0;
    long long p50, p95, p99, maximum, acceptedP99;
    long long submitNs, fullNs, fullCpu, closeNs;
    int status = EXIT_FAILURE;

    memset(fill, 'x', (size_t)fillLen);
    fill[fillLen] = '\0';
    w = (PERF_WORKER*)calloc((size_t)workers, sizeof(*w));
    calls = (PERF_CALL*)calloc((size_t)records, sizeof(*calls));
    samples = (long long*)malloc((size_t)records * sizeof(*samples));
    if(w == NULL || calls == NULL || samples == NULL)
        goto CLEANUP;
    /* Touch sample storage before the measured window. */
    for(int i = 0; i < records; ++i)
        calls[i].ns = -1;

    failure = "create fresh directory";
    if(make_dir(dir, sizeof(dir)) != 0)
        goto CLEANUP;
    dirReady = true;
    failure = "initialize log service and handle";
    if(!ok_status("service init", ENT_LogInit()))
        goto CLEANUP;
    serviceReady = true;
    if(!ok_status("handle init", ENT_LogInitHandle(&log, PERF_MODULE, dir)) ||
       !ok_status("level", ENT_LogSetOption(log, ENT_LOG_LEVEL_E, &level)) ||
       !ok_status("debug", ENT_LogSetOption(log, ENT_LOG_DEBUG_E, &debug)) ||
       !ok_status("retention", ENT_LogSetOption(log, ENT_LOG_MAX_E, &retention)) ||
       !ok_status("queue limit", ENT_LogSetOption(log, ENT_LOG_BUFFER_LIMIT_E, &limit)) ||
       !ok_status("flush batch", ENT_LogSetOption(log, ENT_LOG_FLUSH_BATCH_E, &batch)) ||
       !ok_status("flush interval", ENT_LogSetOption(log, ENT_LOG_FLUSH_INTERVAL_E, &interval)) ||
       !ok_status("buffer mode", ENT_LogSetOption(log, ENT_LOG_BUFFER_E, &buffered)))
        goto CLEANUP;
    failure = "initialize producer gate";
    if(!ok_status("gate lock", UTL_LockInit(&gate.lock, "perf_log_start")) ||
       !ok_status("gate CV", UTL_CVInit(&gate.cv, "perf_log_start")))
        goto CLEANUP;

    for(int i = 0; i < workers; ++i)
    {
        w[i].logHandle = log;
        w[i].gate = &gate;
        w[i].calls = calls + i * perWorker;
        w[i].fill = fill;
        w[i].records = perWorker;
        w[i].id = (unsigned int)i;
        if(i == sFailThreadCreateAt)
        {
            fprintf(stderr, "perf_ent_log: injected partial launch at %d\n", i);
            break;
        }
#ifdef _WIN32
        w[i].thread = CreateThread(NULL, 0, worker_main, &w[i], 0, NULL);
        if(w[i].thread == NULL)
        {
            fprintf(stderr, "perf_ent_log: CreateThread failed (%lu)\n", (unsigned long)GetLastError());
            break;
        }
#else
        {
            int rc = pthread_create(&w[i].thread, NULL, worker_main, &w[i]);
            if(rc != 0)
            {
                fprintf(stderr, "perf_ent_log: pthread_create failed (%d)\n", rc);
                break;
            }
        }
#endif
        started++;
    }
    launchFailed = started != workers;
    sync_check(UTL_LockEnter(gate.lock));
    while(gate.ready < started)
        sync_check(UTL_CVWaitForever(gate.cv, gate.lock, RW_WRITE_E));
    timingOk = measure(&begin) == 0;
    gate.go = true;
    sync_check(UTL_CVWakeAll(gate.cv));
    sync_check(UTL_LockLeave(gate.lock));

    /* Partial launches use the very same release/join path. */
    for(int i = 0; i < started; ++i)
        join_worker(&w[i]);
    if(measure(&submitted) != 0)
        timingOk = false;
    if(!ok_status("buffer stats", ENT_LogGetBufferStats(log, &stats)))
        timingOk = false;
    closeStart = now_ns();
    if(!ok_status("handle close", ENT_LogCloseHandle(log)))
        closeOk = false;
    log = NULL; /* A failed close may already have completed reclamation. */
    handleEnd = now_ns();
    if(!ok_status("service close", ENT_LogClose()))
        closeOk = false;
    serviceReady = false;
    if(measure(&end) != 0)
        timingOk = false;

    for(int i = 0; i < started; ++i)
        if(w[i].clockFailed)
            timingOk = false;
    for(int i = 0; i < records; ++i)
    {
        if(calls[i].outcome == PERF_UNUSED)
            continue;
        if(calls[i].ns < 0)
            timingOk = false;
        samples[attempted++] = calls[i].ns;
        if(calls[i].outcome == PERF_ACCEPTED)
            accepted++;
        else if(calls[i].outcome == PERF_REJECTED)
            rejected++;
        else
        {
            if(errors == 0)
                fprintf(stderr, "perf_ent_log: unexpected result worker=%d seq=%d status=%d\n",
                        i / perWorker, i % perWorker, calls[i].sts);
            errors++;
        }
    }
    if(launchFailed)
        fprintf(stderr, "perf_ent_log: thread launch incomplete (%d/%d joined)\n", started, workers);
    failure = "close handle/service";
    if(!closeOk)
        goto CLEANUP;
    check.calls = calls;
    check.fill = fill;
    check.workers = workers;
    check.perWorker = perWorker;
    check.body = body;
    failure = "file readback";
    if(verify_records(dir, &check, records, accepted) != 0)
        goto CLEANUP;
    failure = "record accounting";
    if(errors != 0)
    {
        fprintf(stderr, "perf_ent_log: attempted=%d accepted=%d rejected=%d errors=%d written=%d\n",
                attempted, accepted, rejected, errors, check.written);
        goto CLEANUP;
    }
    failure = "timing/queue accounting";
    if(!timingOk || attempted != started * perWorker ||
       stats.limitBytes != limit || stats.queuedBytes > limit ||
       stats.rejectedMessages != (uint64_t)rejected ||
       (!buffered && (stats.queuedBytes != 0 || rejected != 0)) ||
       attempted <= 0)
        goto CLEANUP;
    failure = "measurement windows";
    if(begin.wall >= submitted.wall || submitted.wall > closeStart ||
       closeStart > handleEnd || handleEnd > end.wall ||
       begin.cpu > submitted.cpu || submitted.cpu > end.cpu)
        goto CLEANUP;
    if(launchFailed)
    {
        failure = "partial launch not verified";
        if(sFailThreadCreateAt >= 0 && attempted == accepted && accepted == check.written)
        {
            failure = "partial launch cleanup";
            if(scan_dir(dir, NULL) != 0 || drop_dir(dir) != 0)
                goto CLEANUP;
            dirReady = false;
            sPartialVerified = true;
            failure = "expected partial launch";
        }
        goto CLEANUP;
    }
    expectedOk = (expect != PERF_ALL_ACCEPT || accepted == records) &&
                 (expect != PERF_ALL_REJECT || rejected == records);
    /* Retain files and report the verified counts even for unexpected
     * overload in a lossless profile. */
    if(expectedOk)
    {
        failure = "remove verified synthetic files";
        if(scan_dir(dir, NULL) != 0 || drop_dir(dir) != 0)
            goto CLEANUP;
        dirReady = false;
    }
    else
        fprintf(stderr, "perf_ent_log: unexpected classification accepted=%d rejected=%d written=%d\n",
                accepted, rejected, check.written);

    qsort(samples, (size_t)attempted, sizeof(*samples), cmp_ns);
    p50 = percentile(samples, attempted, 50);
    p95 = percentile(samples, attempted, 95);
    p99 = percentile(samples, attempted, 99);
    maximum = samples[attempted - 1];
    {
        int n = 0;
        for(int i = 0; i < records; ++i)
            if(calls[i].outcome == PERF_ACCEPTED)
                samples[n++] = calls[i].ns;
        qsort(samples, (size_t)n, sizeof(*samples), cmp_ns);
        acceptedP99 = percentile(samples, n, 99);
    }
    submitNs = submitted.wall - begin.wall;
    fullNs = end.wall - begin.wall;
    fullCpu = end.cpu - begin.cpu;
    closeNs = end.wall - closeStart;
    printf("log_measure measurement_version=2 mode=%s producers=%d body_bytes=%d "
           "attempts=%d accepted=%d rejected=%d errors=%d written=%d verified=1 files=%d "
           "queue_limit_bytes=%llu queued_after_submit_bytes=%llu rejected_counter=%llu "
           "flush_batch=%d flush_interval_ms=%d "
           "submit_ns=%lld submit_cpu_ns=%lld stats_ns=%lld handle_close_ns=%lld "
           "service_close_ns=%lld close_ns=%lld drain_ns=%lld full_ns=%lld full_cpu_ns=%lld "
           "latency_samples=%d latency_p50_ns=%lld latency_p95_ns=%lld latency_p99_ns=%lld "
           "latency_max_ns=%lld accepted_latency_samples=%d accepted_latency_p99_ns=%lld "
           "submit_attempts_per_sec=%.3f submit_accepted_per_sec=%.3f written_per_sec=%.3f "
           "cpu_ns_per_written=%.3f cpu_ns_per_attempt=%.3f body_bytes_written=%lld\n",
           buffered ? "buffered" : "sync", workers, body, attempted, accepted,
           rejected, errors, check.written, check.files,
           (unsigned long long)stats.limitBytes, (unsigned long long)stats.queuedBytes,
           (unsigned long long)stats.rejectedMessages, batch, interval,
           submitNs, submitted.cpu - begin.cpu, closeStart - submitted.wall,
           handleEnd - closeStart, end.wall - handleEnd, closeNs,
           end.wall - submitted.wall, fullNs, fullCpu, attempted, p50, p95, p99,
           maximum, accepted, acceptedP99, attempted * 1e9 / (double)submitNs,
           accepted * 1e9 / (double)submitNs, check.written * 1e9 / (double)fullNs,
           check.written > 0 ? (double)fullCpu / check.written : -1.0,
           (double)fullCpu / attempted, (long long)body * check.written);
    failure = "write observation";
    if(fflush(stdout) == 0 && !ferror(stdout))
    {
        if(expectedOk)
            status = EXIT_SUCCESS;
        else
            failure = "unexpected return classification";
    }

CLEANUP:
    if(log != NULL)
        (void)ok_status("cleanup handle", ENT_LogCloseHandle(log));
    if(serviceReady)
        (void)ok_status("cleanup service", ENT_LogClose());
    if(gate.cv != NULL)
        sync_check(UTL_CVClose(&gate.cv));
    if(gate.lock != NULL)
        sync_check(UTL_LockClose(&gate.lock));
    if(status != EXIT_SUCCESS)
        fprintf(stderr, "perf_ent_log: %s\n", failure);
    if(dirReady)
        fprintf(stderr, "perf_ent_log: retained synthetic directory %s\n", dir);
    free(samples);
    free(calls);
    free(w);
    return status;
}

static int test_missing_record(void)
{
    char dir[512], path[1024], fill[64];
    PERF_CALL calls[2] = {{0}};
    PERF_VERIFY v = {0};
    FILE* fp;
    int n, failed, retained;
    int fillLen = 64 - PERF_HEADER_BYTES - 1;

    if(make_dir(dir, sizeof(dir)) != 0)
        return EXIT_FAILURE;
    n = snprintf(path, sizeof(path), "%s%s" PERF_MODULE "_20000101.log", dir, ENT_FILE_SEP);
    if(n < 0 || (size_t)n >= sizeof(path))
        return EXIT_FAILURE;
    memset(fill, 'x', (size_t)fillLen);
    fill[fillLen] = '\0';
    fp = fopen(path, "wb");
    if(fp == NULL)
        return EXIT_FAILURE;
    failed = fprintf(fp, "[Time 20000101 00:00:00.000] [ INFO] [tid     1] "
                     PERF_MARK "%02u:%08u:%s\n", 0u, 0u, fill) < 0;
    if(fclose(fp) != 0 || failed)
        return EXIT_FAILURE;

    calls[0].outcome = calls[1].outcome = PERF_ACCEPTED;
    v.calls = calls;
    v.fill = fill;
    v.workers = 1;
    v.perWorker = 2;
    v.body = 64;
    failed = verify_records(dir, &v, 2, 2) != 0 && v.written == 1;
    fp = fopen(path, "rb");
    retained = fp != NULL;
    if(fp != NULL && fclose(fp) != 0)
        retained = false;
    /* This is an expected fixture failure, not an invalid benchmark trial. */
    if(scan_dir(dir, NULL) != 0 || drop_dir(dir) != 0)
        return EXIT_FAILURE;
    return failed && retained ? EXIT_SUCCESS : EXIT_FAILURE;
}

static int run_matrix(int records)
{
    const int producers[] = {1, 4};
    const int bodies[] = {64, 2048};
    for(int mode = 0; mode < 2; ++mode)
        for(int p = 0; p < 2; ++p)
            for(int b = 0; b < 2; ++b)
                if(run_case(mode != 0, producers[p], bodies[b], records,
                            PERF_QUEUE_BYTES, PERF_ALL_ACCEPT) != EXIT_SUCCESS)
                    return EXIT_FAILURE;
    return EXIT_SUCCESS;
}

static int parse_int(const char* arg, int lo, int hi, int* out)
{
    char* end;
    long value;
    errno = 0;
    value = strtol(arg, &end, 10);
    if(errno != 0 || *arg == '\0' || *end != '\0' || value < lo || value > hi)
        return -1;
    *out = (int)value;
    return 0;
}

int main(int argc, char** argv)
{
    int producers, body, records, limit;
#ifdef _WIN32
    if(!QueryPerformanceFrequency(&sFrequency) || sFrequency.QuadPart <= 0 ||
       !QueryPerformanceCounter(&sCounterOrigin) || sCounterOrigin.QuadPart < 0)
        return EXIT_FAILURE;
#endif
    if(argc == 1)
        return run_matrix(4096);
    if(argc == 2 && strcmp(argv[1], "--test-accounting") == 0)
    {
        if(run_matrix(512) != EXIT_SUCCESS || test_missing_record() != EXIT_SUCCESS)
            return EXIT_FAILURE;
        return run_case(true, 4, 64, 512, 1, PERF_ALL_REJECT);
    }
    if(argc == 2 && strcmp(argv[1], "--test-partial-start") == 0)
    {
        int partial, recovered, joined;
        bool verified;
        sFailThreadCreateAt = 1;
        sJoinedWorkers = 0;
        sPartialVerified = false;
        partial = run_case(false, 3, 64, 192, PERF_QUEUE_BYTES, PERF_ANY);
        joined = sJoinedWorkers;
        verified = sPartialVerified;
        sFailThreadCreateAt = -1;
        if(partial != EXIT_FAILURE || joined != 1 || !verified)
            return EXIT_FAILURE;
        sJoinedWorkers = 0;
        recovered = run_case(false, 3, 64, 192, PERF_QUEUE_BYTES, PERF_ALL_ACCEPT);
        return recovered == EXIT_SUCCESS && sJoinedWorkers == 3 ?
               EXIT_SUCCESS : EXIT_FAILURE;
    }
    if((argc != 6 && (argc != 7 || strcmp(argv[6], "--require-all") != 0)) ||
       (strcmp(argv[1], "sync") != 0 && strcmp(argv[1], "buffered") != 0) ||
       parse_int(argv[2], 1, PERF_MAX_WORKERS, &producers) != 0 ||
       parse_int(argv[3], 64, PERF_MAX_BODY, &body) != 0 || (body != 64 && body != 2048) ||
       parse_int(argv[4], producers, PERF_MAX_RECORDS, &records) != 0 || records % producers != 0 ||
       parse_int(argv[5], 1, 256 * 1024 * 1024, &limit) != 0)
    {
        fprintf(stderr, "usage: %s sync|buffered producers body_bytes(64|2048) total_records queue_limit_bytes [--require-all]\n",
                argv[0]);
        return EXIT_FAILURE;
    }
    return run_case(strcmp(argv[1], "buffered") == 0, producers, body, records,
                    (size_t)limit, argc == 7 ? PERF_ALL_ACCEPT : PERF_ANY);
}

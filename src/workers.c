// CPU work on several threads.
// Reference: docs/code/shotrun.md

#include "workers.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>

#define WORKERS_MOST 16     // threads at most, with the calling one

typedef struct {
    void (*fn)(void *ctx, int i);
    void *ctx;
    int count;
    atomic_int next;
} Job;

static void *Work(void *arg)
{
    Job *j = arg;
    for (int i; (i = atomic_fetch_add(&j->next, 1)) < j->count; ) j->fn(j->ctx, i);
    return NULL;
}

void WorkersRun(int count, void (*fn)(void *ctx, int i), void *ctx)
{
    Job j = { .fn = fn, .ctx = ctx, .count = count };
    atomic_init(&j.next, 0);
    pthread_t thread[WORKERS_MOST - 1];
    int threads = 0;
    while (threads < WORKERS_MOST - 1 && threads + 1 < count && pthread_create(&thread[threads], NULL, Work, &j) == 0) threads++;
    Work(&j);
    for (int t = 0; t < threads; t++) pthread_join(thread[t], NULL);
}

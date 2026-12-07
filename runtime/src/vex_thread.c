
/* VEX Runtime — POSIX threading */

#include "../include/vex_rt.h"

#include <pthread.h>
#include <errno.h>
#include <stdio.h>
#include <stdint.h>
#include <time.h>
#include <string.h>

#define VEX_THREAD_ALIGNMENT 8u

typedef struct {
    void (*fn)(void *);
    void *arg;
} VexThreadStart;

static _Noreturn void thread_panic(const char *operation, int error)
{
    char message[256];

    int n = snprintf(
        message, sizeof(message),
        "VEX threading failure: %s: %s",
        operation, strerror(error)
    );

    if (n < 0)
        vex_panic("VEX threading failure",
                  sizeof("VEX threading failure") - 1,
                  __FILE__, __LINE__);

    size_t length = (size_t)n;
    if (length >= sizeof(message))
        length = sizeof(message) - 1;

    vex_panic(message, length, __FILE__, __LINE__);
}

static void thread_check(int result, const char *operation)
{
    if (result != 0)
        thread_panic(operation, result);
}

static void *thread_entry(void *opaque)
{
    VexThreadStart *start = (VexThreadStart *)opaque;
    void (*fn)(void *) = start->fn;
    void *arg = start->arg;

    vex_free(start, sizeof(*start), VEX_THREAD_ALIGNMENT);

    fn(arg);
    return NULL;
}

VexThread vex_thread_spawn(void (*fn)(void *), void *arg)
{
    if (!fn)
        vex_panic_null(__FILE__, __LINE__);

    pthread_t *thread = (pthread_t *)vex_alloc(
        sizeof(*thread), VEX_THREAD_ALIGNMENT
    );

    VexThreadStart *start = (VexThreadStart *)vex_alloc(
        sizeof(*start), VEX_THREAD_ALIGNMENT
    );

    start->fn = fn;
    start->arg = arg;

    int result = pthread_create(thread, NULL, thread_entry, start);

    if (result != 0) {
        vex_free(start, sizeof(*start), VEX_THREAD_ALIGNMENT);
        vex_free(thread, sizeof(*thread), VEX_THREAD_ALIGNMENT);
        thread_panic("pthread_create", result);
    }

    return (VexThread)thread;
}

void vex_thread_join(VexThread handle)
{
    if (!handle)
        vex_panic_null(__FILE__, __LINE__);

    pthread_t *thread = (pthread_t *)handle;

    int result = pthread_join(*thread, NULL);

    if (result != 0)
        thread_panic("pthread_join", result);

    vex_free(thread, sizeof(*thread), VEX_THREAD_ALIGNMENT);
}

void vex_thread_detach(VexThread handle)
{
    if (!handle)
        vex_panic_null(__FILE__, __LINE__);

    pthread_t *thread = (pthread_t *)handle;

    int result = pthread_detach(*thread);

    if (result != 0)
        thread_panic("pthread_detach", result);

    vex_free(thread, sizeof(*thread), VEX_THREAD_ALIGNMENT);
}

void vex_thread_sleep_ms(uint64_t ms)
{
    struct timespec request;

    request.tv_sec = (time_t)(ms / 1000);
    request.tv_nsec = (long)((ms % 1000) * 1000000ULL);

    if ((uint64_t)request.tv_sec != ms / 1000)
        vex_panic_overflow(__FILE__, __LINE__);

    while (nanosleep(&request, &request) != 0) {
        if (errno == EINTR)
            continue;

        thread_panic("nanosleep", errno);
    }
}

VexMutex vex_mutex_new(void)
{
    pthread_mutex_t *mutex = (pthread_mutex_t *)vex_alloc(
        sizeof(*mutex), VEX_THREAD_ALIGNMENT
    );

    int result = pthread_mutex_init(mutex, NULL);

    if (result != 0) {
        vex_free(mutex, sizeof(*mutex), VEX_THREAD_ALIGNMENT);
        thread_panic("pthread_mutex_init", result);
    }

    return (VexMutex)mutex;
}

void vex_mutex_lock(VexMutex handle)
{
    if (!handle)
        vex_panic_null(__FILE__, __LINE__);

    thread_check(
        pthread_mutex_lock((pthread_mutex_t *)handle),
        "pthread_mutex_lock"
    );
}

bool vex_mutex_try_lock(VexMutex handle)
{
    if (!handle)
        vex_panic_null(__FILE__, __LINE__);

    int result = pthread_mutex_trylock((pthread_mutex_t *)handle);

    if (result == 0)
        return true;

    if (result == EBUSY)
        return false;

    thread_panic("pthread_mutex_trylock", result);
}

void vex_mutex_unlock(VexMutex handle)
{
    if (!handle)
        vex_panic_null(__FILE__, __LINE__);

    thread_check(
        pthread_mutex_unlock((pthread_mutex_t *)handle),
        "pthread_mutex_unlock"
    );
}

void vex_mutex_free(VexMutex handle)
{
    if (!handle)
        return;

    pthread_mutex_t *mutex = (pthread_mutex_t *)handle;

    thread_check(
        pthread_mutex_destroy(mutex),
        "pthread_mutex_destroy"
    );

    vex_free(mutex, sizeof(*mutex), VEX_THREAD_ALIGNMENT);
}

VexCondVar vex_condvar_new(void)
{
    pthread_cond_t *condition = (pthread_cond_t *)vex_alloc(
        sizeof(*condition), VEX_THREAD_ALIGNMENT
    );

    int result = pthread_cond_init(condition, NULL);

    if (result != 0) {
        vex_free(condition, sizeof(*condition), VEX_THREAD_ALIGNMENT);
        thread_panic("pthread_cond_init", result);
    }

    return (VexCondVar)condition;
}

void vex_condvar_wait(VexCondVar cv, VexMutex mutex)
{
    if (!cv || !mutex)
        vex_panic_null(__FILE__, __LINE__);

    thread_check(
        pthread_cond_wait(
            (pthread_cond_t *)cv,
            (pthread_mutex_t *)mutex
        ),
        "pthread_cond_wait"
    );
}

void vex_condvar_notify_one(VexCondVar cv)
{
    if (!cv)
        vex_panic_null(__FILE__, __LINE__);

    thread_check(
        pthread_cond_signal((pthread_cond_t *)cv),
        "pthread_cond_signal"
    );
}

void vex_condvar_notify_all(VexCondVar cv)
{
    if (!cv)
        vex_panic_null(__FILE__, __LINE__);

    thread_check(
        pthread_cond_broadcast((pthread_cond_t *)cv),
        "pthread_cond_broadcast"
    );
}

void vex_condvar_free(VexCondVar cv)
{
    if (!cv)
        return;

    pthread_cond_t *condition = (pthread_cond_t *)cv;

    thread_check(
        pthread_cond_destroy(condition),
        "pthread_cond_destroy"
    );

    vex_free(condition, sizeof(*condition), VEX_THREAD_ALIGNMENT);
}

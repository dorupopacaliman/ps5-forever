/* See mic.h. Audio stays in memory; the log never says more than open/close. */
#include "mic.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

int sceAudioInInit(void);
int sceAudioInOpen(int user, unsigned type, unsigned index, unsigned grain, unsigned rate, unsigned format);
int sceAudioInInput(int port, void *samples);
int sceAudioInClose(int port);
int sceUserServiceGetInitialUser(int *user);
int sceKernelDebugOutText(int channel, const char *text);

enum
{
    GRAIN = 256,                /* 16 ms, the size Voice-to-Text has always used */
    RING = 32 * GRAIN,          /* 512 ms */
    LISTENERS = 4,
    RETRY_SECONDS = 2,
    SHUTDOWN_MS = 500,
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static struct { int used, error, user; uint64_t at; } listeners[LISTENERS];
static int16_t ring[RING];
static uint64_t written;
static int running, stopping;

static void note(const char *event, int status)
{
    char line[96];
    snprintf(line, sizeof(line), "microphone event=%s status=%#x\n", event, (unsigned)status);
    sceKernelDebugOutText(0, line);
}

/* With the lock held; returns early when something changes. */
static void wait_ms(unsigned ms)
{
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += ms / 1000;
    until.tv_nsec += (long)(ms % 1000) * 1000000;
    if (until.tv_nsec >= 1000000000) { until.tv_sec++; until.tv_nsec -= 1000000000; }
    pthread_cond_timedwait(&changed, &lock, &until);
}

/* The first listener that still hears; a failed one waits to be closed. */
static int active_listener(void)
{
    for (int i = 0; i < LISTENERS; i++)
        if (listeners[i].used && !listeners[i].error) return i;
    return -1;
}

static void *microphone(void *unused)
{
    int port = -1, ready = 0, first;

    (void)unused;
    pthread_mutex_lock(&lock);
    while (!stopping)
    {
        int16_t block[GRAIN] __attribute__((aligned(64)));
        int result, user;

        if ((first = active_listener()) < 0)
        {
            if (port >= 0)
            {
                pthread_mutex_unlock(&lock);
                note("close", sceAudioInClose(port));
                port = -1;
                pthread_mutex_lock(&lock);
            }
            else pthread_cond_wait(&changed, &lock);
            continue;
        }
        user = listeners[first].user;
        pthread_mutex_unlock(&lock);
        result = 0;
        if (port < 0)
        {
            if (!ready) { result = sceAudioInInit(); ready = result >= 0; }
            if (ready) result = port = sceAudioInOpen(user, 1, 0, GRAIN, 16000, 0);
            note("open", result);
        }
        if (result >= 0)
        {
            result = sceAudioInInput(port, block);
            if (result < 0) note("error", result);
        }
        if (result < 0 && port >= 0) { sceAudioInClose(port); port = -1; }
        pthread_mutex_lock(&lock);
        if (result < 0)
        {
            for (int i = 0; i < LISTENERS; i++)
                if (listeners[i].used) listeners[i].error = result;
        }
        else
        {
            memcpy(ring + written % RING, block, sizeof(block));
            written += GRAIN;
        }
        pthread_cond_broadcast(&changed);
    }
    pthread_mutex_unlock(&lock);
    if (port >= 0) sceAudioInClose(port);
    pthread_mutex_lock(&lock);
    running = 0;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
    return NULL;
}

/* With the lock held. */
static int open_listener(int user)
{
    int i;

    if (stopping) return -1;
    if (!running)
    {
        pthread_t thread;
        if (pthread_create(&thread, NULL, microphone, NULL)) return -1;
        pthread_detach(thread);
        running = 1;
    }
    for (i = 0; i < LISTENERS && listeners[i].used; i++) ;
    if (i == LISTENERS) return -1;
    listeners[i].used = 1;
    listeners[i].error = 0;
    listeners[i].user = user;
    listeners[i].at = written;
    pthread_cond_broadcast(&changed);
    return i;
}

/* With the lock held. */
static int take_samples(int listener, int16_t *samples, unsigned count)
{
    uint64_t waiting = written - listeners[listener].at;

    if (waiting > RING) { listeners[listener].at = written - RING; waiting = RING; }
    if (count > waiting) count = waiting;
    for (unsigned i = 0; i < count; i++) samples[i] = ring[(listeners[listener].at + i) % RING];
    listeners[listener].at += count;
    return count ? (int)count : listeners[listener].error;
}

int pw_mic_open(int user)
{
    int listener;

    pthread_mutex_lock(&lock);
    listener = open_listener(user);
    pthread_mutex_unlock(&lock);
    return listener;
}

int pw_mic_read(int listener, int16_t *samples, unsigned count, unsigned wait)
{
    int result;

    pthread_mutex_lock(&lock);
    if (!(result = take_samples(listener, samples, count)) && !stopping)
    {
        wait_ms(wait);
        result = take_samples(listener, samples, count);
    }
    if (!result && stopping) result = -1;
    pthread_mutex_unlock(&lock);
    return result;
}

void pw_mic_close(int listener)
{
    pthread_mutex_lock(&lock);
    listeners[listener].used = 0;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
}

int pw_title_microphone(int16_t *samples, unsigned int count, int wanted)
{
    static int listener = -1;
    static time_t retry;
    struct timespec now;
    int result = 0;

    if (!wanted && listener < 0) return 0;
    /* Busy: the caller asks again in 5 ms, and the ring keeps the samples. */
    if (pthread_mutex_trylock(&lock)) return 0;
    if (!wanted)
    {
        listeners[listener].used = 0;
        listener = -1;
        pthread_cond_broadcast(&changed);
    }
    else if (listener < 0)
    {
        int user;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec >= retry)
        {
            retry = now.tv_sec + RETRY_SECONDS;
            if (!sceUserServiceGetInitialUser(&user)) listener = open_listener(user);
        }
        if (listener < 0) result = -1;
    }
    else if ((result = take_samples(listener, samples, count)) < 0)
    {
        /* Tried again after RETRY_SECONDS, for example once a controller is back. */
        listeners[listener].used = 0;
        listener = -1;
        pthread_cond_broadcast(&changed);
    }
    pthread_mutex_unlock(&lock);
    return result;
}

void pw_mic_shutdown(void)
{
    pthread_mutex_lock(&lock);
    stopping = 1;
    pthread_cond_broadcast(&changed);
    for (int waited = 0; running && waited < SHUTDOWN_MS; waited += 20) wait_ms(20);
    if (running) note("shutdown_timeout", 0);
    pthread_mutex_unlock(&lock);
}

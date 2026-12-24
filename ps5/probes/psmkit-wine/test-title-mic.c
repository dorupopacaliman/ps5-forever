/* The shared microphone (title/mic.c) against a simulated console. */
#include "../../title/mic.h"

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static atomic_int opened, opens, inputs_after_close, open_result = 7, input_result = 256, stuck;
static int16_t next_sample = 1;

static double seconds(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec + now.tv_nsec / 1e9;
}
int sceAudioInInit(void) { return 0; }
int sceAudioInOpen(int user, unsigned type, unsigned index, unsigned grain, unsigned rate, unsigned format)
{
    assert(user == 42 && type == 1 && !index && grain == 256 && rate == 16000 && !format);
    if (open_result < 0) return open_result;
    assert(!opened); /* the port is never opened twice */
    opened = 1;
    opens++;
    return open_result;
}
int sceAudioInInput(int port, void *samples)
{
    int16_t *out = samples;
    assert(port == 7 && !((uintptr_t)samples & 63));
    if (!opened) inputs_after_close++;
    while (stuck) usleep(1000);
    usleep(1000);
    if (input_result < 0) return input_result;
    for (int i = 0; i < 256; i++) out[i] = next_sample++;
    return 256;
}
int sceAudioInClose(int port) { assert(port == 7 && opened); opened = 0; return 0; }
int sceUserServiceGetInitialUser(int *user) { *user = 42; return 0; }
int sceKernelDebugOutText(int channel, const char *text) { assert(!channel && strlen(text) < 95); return 0; }

static void wait_closed(void)
{
    double until = seconds() + 2;
    while (opened && seconds() < until) usleep(500);
    assert(!opened);
}
/* Every sample follows the one before: nothing lost, repeated or shuffled. */
static void check(const int16_t *samples, int count, int *have, int16_t *last)
{
    for (int i = 0; i < count; i++)
    {
        assert(!*have || samples[i] == (int16_t)(*last + 1));
        *last = samples[i];
        *have = 1;
    }
}
static void *voice_to_text(void *result)
{
    int listener = pw_mic_open(42), have = 0, total = 0;
    int16_t samples[256], last = 0;
    assert(listener >= 0);
    while (total < 30 * 256)
    {
        int count = pw_mic_read(listener, samples, 256, 100);
        assert(count >= 0);
        check(samples, count, &have, &last);
        total += count;
    }
    pw_mic_close(listener);
    *(int *)result = total;
    return NULL;
}

int main(void)
{
    int16_t samples[256], last = 0;
    int have = 0, total = 0, other = 0, count;
    pthread_t thread;
    double from;

    /* Nobody listens: the microphone stays closed. */
    assert(!pw_title_microphone(samples, 256, 0));
    usleep(5000);
    assert(!opens);

    /* WoW alone, then together with Voice-to-Text, on one port. */
    from = seconds();
    while (total < 100 * 256 && seconds() < from + 5)
    {
        count = pw_title_microphone(samples, 256, 1);
        assert(count >= 0);
        check(samples, count, &have, &last);
        if (!total && count) assert(!pthread_create(&thread, NULL, voice_to_text, &other));
        total += count;
        usleep(300);
    }
    assert(total >= 100 * 256);
    pthread_join(thread, NULL);
    assert(other == 30 * 256 && opens == 1 && opened);
    /* Also through Voice-to-Text's end; then WoW stops and it closes. */
    pw_title_microphone(samples, 256, 0);
    wait_closed();
    assert(!inputs_after_close);

    /* Voice-to-Text alone, as before this change. */
    voice_to_text(&other);
    wait_closed();
    assert(opens == 2);

    /* WoW's sound thread stops asking without saying so, or its last word is
     * lost: the microphone closes anyway, and opens again when asked. */
    from = seconds();
    while (pw_title_microphone(samples, 256, 1) <= 0) { assert(seconds() < from + 6); usleep(1000); }
    assert(opens == 3);
    wait_closed();
    assert(!pw_title_microphone(samples, 256, 0));
    from = seconds();
    while (pw_title_microphone(samples, 256, 1) <= 0) { assert(seconds() < from + 6); usleep(1000); }
    assert(opens == 4);
    /* It stays open for longer than that while WoW asks. */
    from = seconds();
    while (seconds() < from + 1.5) { assert(pw_title_microphone(samples, 256, 1) >= 0); usleep(5000); }
    assert(opened && opens == 4);
    /* Voice-to-Text keeps it open after WoW went silent. */
    int other_listener = pw_mic_open(42);
    from = seconds();
    while (seconds() < from + 1.5) assert(pw_mic_read(other_listener, samples, 256, 100) >= 0);
    assert(opened && opens == 4);
    pw_mic_close(other_listener);
    wait_closed();

    /* The microphone fails: every listener hears of it, and WoW tries again. */
    int listener = pw_mic_open(42);
    while (!pw_mic_read(listener, samples, 256, 100)) ;
    for (int i = 0; i < 50 && pw_title_microphone(samples, 256, 1) <= 0; i++) usleep(1000);
    input_result = -5;
    from = seconds();
    while ((count = pw_mic_read(listener, samples, 256, 100)) >= 0) assert(seconds() < from + 2);
    assert(count == -5);
    pw_mic_close(listener);
    while ((count = pw_title_microphone(samples, 256, 1)) >= 0) assert(seconds() < from + 2);
    wait_closed();
    input_result = 256;
    while (pw_title_microphone(samples, 256, 1) <= 0) { assert(seconds() < from + 6); usleep(1000); }
    pw_title_microphone(samples, 256, 0);
    wait_closed();

    /* It cannot be opened at all. */
    open_result = -9;
    listener = pw_mic_open(42);
    from = seconds();
    while (!(count = pw_mic_read(listener, samples, 256, 100))) assert(seconds() < from + 2);
    assert(count == -9);
    pw_mic_close(listener);
    open_result = 7;

    /* There is room for four listeners. */
    int all[4];
    for (int i = 0; i < 4; i++) assert((all[i] = pw_mic_open(42)) >= 0);
    assert(pw_mic_open(42) == -1);
    for (int i = 0; i < 4; i++) pw_mic_close(all[i]);
    wait_closed();

    /* A console call that never returns must not hold up the exit. */
    listener = pw_mic_open(42);
    while (pw_mic_read(listener, samples, 256, 100) <= 0) ;
    stuck = 1;
    usleep(5000);
    from = seconds();
    pw_mic_shutdown();
    assert(seconds() - from < 1.5);
    assert(pw_mic_open(42) == -1);
    assert(pw_title_microphone(samples, 256, 1) == -1);
    stuck = 0;
    wait_closed();
    puts("title mic: one port, two listeners, failure and retry, exit PASS");
    return 0;
}

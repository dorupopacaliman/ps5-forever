/* wineps5audio.drv's shared memory (bridge.c) and microphone conversion (capture.c). */
#include "bridge.h"
#include "capture.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SECOND 1000000000ull
static float mixed[2 * PS5_AUDIO_GRAIN];

static uint64_t now_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * SECOND + now.tv_nsec;
}
static const int16_t *grain(int value)
{
    static int16_t samples[2 * PS5_AUDIO_GRAIN];
    for (int i = 0; i < 2 * PS5_AUDIO_GRAIN; i++) samples[i] = value;
    return samples;
}
/* The mixed grain's value, which must be the same in every sample. */
static int mix(struct ps5_bridge *bridge)
{
    memset(mixed, 0, sizeof(mixed));
    ps5_bridge_mix(bridge, mixed);
    for (int i = 1; i < 2 * PS5_AUDIO_GRAIN; i++) assert(mixed[i] == mixed[0]);
    return lrintf(mixed[0] * 32768.0f);
}

static void test_playing(void)
{
    struct ps5_bridge *bridge = calloc(1, sizeof(*bridge));
    int slot = -1, slots[PS5_BRIDGE_VOICES + 1];
    uint64_t now = 100 * SECOND;

    assert(!ps5_bridge_playing(bridge) && !mix(bridge));
    /* Silence goes first, so that a late grain is not heard. */
    assert(ps5_bridge_play(bridge, &slot, 10, grain(100), now) == PS5_BRIDGE_TARGET && !slot);
    assert(ps5_bridge_playing(bridge));
    assert(ps5_bridge_play(bridge, &slot, 10, grain(200), now) == PS5_BRIDGE_TARGET + 1);
    for (int i = 0; i < PS5_BRIDGE_TARGET - 1; i++) assert(!mix(bridge));
    assert(mix(bridge) == 100 && mix(bridge) == 200 && !mix(bridge));
    assert(!ps5_bridge_playing(bridge));

    /* Nobody listens: the ring fills up and never overruns. Afterwards the
     * parent drops the backlog down to the usual delay. */
    for (int i = 1; i < 100; i++)
        assert(ps5_bridge_play(bridge, &slot, 10, grain(i), now) <= PS5_BRIDGE_GRAINS);
    assert(ps5_bridge_play(bridge, &slot, 10, grain(1), now) == PS5_BRIDGE_GRAINS);
    int first = mix(bridge), left = 1;
    while (ps5_bridge_playing(bridge)) { assert(mix(bridge) == first + left); left++; }
    assert(left == PS5_BRIDGE_TARGET);

    /* Children add up; a fifth has to wait until one has been quiet. */
    memset(bridge, 0, sizeof(*bridge));
    for (int i = 0; i <= PS5_BRIDGE_VOICES; i++)
    {
        slots[i] = -1;
        int waiting = ps5_bridge_play(bridge, &slots[i], 20 + i, grain(1 << i), now);
        assert(i == PS5_BRIDGE_VOICES ? waiting == -1 : waiting == PS5_BRIDGE_TARGET);
    }
    for (int i = 0; i < PS5_BRIDGE_TARGET - 1; i++) assert(!mix(bridge));
    assert(mix(bridge) == 1 + 2 + 4 + 8);
    now += 3 * SECOND;
    assert(ps5_bridge_play(bridge, &slots[0], 20, grain(5), now) == PS5_BRIDGE_TARGET);
    assert(ps5_bridge_play(bridge, &slots[4], 24, grain(7), now) == PS5_BRIDGE_TARGET && slots[4] == 1);
    for (int i = 0; i < PS5_BRIDGE_TARGET - 1; i++) assert(!mix(bridge));
    assert(mix(bridge) == 12);

    /* Nonsense left behind in a slot heals and never reads outside the ring. */
    bridge->voices[2].read = 1234567;
    bridge->voices[2].written = 3;
    for (int i = 0; i < 2 * PS5_BRIDGE_TARGET; i++) mix(bridge);
    assert(!ps5_bridge_playing(bridge));
    free(bridge);
}

static void test_microphone(void)
{
    struct ps5_bridge *bridge = calloc(1, sizeof(*bridge));
    uint64_t now = 100 * SECOND, one, two;
    int16_t samples[PS5_BRIDGE_MIC_FRAMES], block[160];
    int16_t value = 0;

    assert(!ps5_bridge_mic_wanted(bridge, now));
    ps5_bridge_want_mic(bridge, now);
    assert(ps5_bridge_mic_wanted(bridge, now + SECOND / 5));
    assert(!ps5_bridge_mic_wanted(bridge, now + SECOND / 2)); /* the process died */

    one = two = ps5_bridge_mic_position(bridge);
    for (int i = 0, seen = 0; i < 500; i++)
    {
        for (int k = 0; k < 160; k++) block[k] = value++;
        ps5_bridge_write_mic(bridge, block, 160);
        uint32_t count = ps5_bridge_read_mic(bridge, &one, samples, 100);
        count += ps5_bridge_read_mic(bridge, &one, samples + count, 100);
        assert(count == 160);
        for (int k = 0; k < 160; k++) assert(samples[k] == (int16_t)seen++);
    }
    /* A reader that slept skips ahead instead of reading what is overwritten. */
    uint32_t count = ps5_bridge_read_mic(bridge, &two, samples, PS5_BRIDGE_MIC_FRAMES);
    assert(count == PS5_BRIDGE_MIC_FRAMES / 4 && samples[count - 1] == (int16_t)(value - 1));
    assert(!ps5_bridge_read_mic(bridge, &two, samples, 10));
    free(bridge);
}

/* Two real processes at the game's pace, both badly scheduled. */
static void test_processes(void)
{
    struct ps5_bridge *bridge = mmap(NULL, sizeof(*bridge), PROT_READ | PROT_WRITE,
                                     MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    const uint64_t step = SECOND * PS5_AUDIO_GRAIN / PS5_AUDIO_RATE;
    const int grains = 300;
    int status, last = 0, heard = 0;
    uint64_t due;
    pid_t child;

    assert(bridge != MAP_FAILED);
    if (!(child = fork()))
    {
        int slot = -1;
        int64_t correction = 0;
        unsigned seed = 1;
        due = now_ns();
        for (int i = 1; i <= grains; i++)
        {
            int waiting = ps5_bridge_play(bridge, &slot, getpid(), grain(i), now_ns());
            if (waiting < 0) _exit(1);
            correction = (waiting - PS5_BRIDGE_TARGET) * (int64_t)step / 64;
            due += step + correction;
            uint64_t until = due + rand_r(&seed) % (2 * step), now = now_ns();
            if (until > now) usleep((until - now) / 1000);
        }
        _exit(0);
    }
    due = now_ns();
    unsigned seed = 2;
    while (heard < grains && now_ns() < due + 5 * SECOND)
    {
        int value = mix(bridge);
        if (value) { assert(value == last + 1); last = value; heard++; }
        else if (heard) assert(!"a gap inside the sound");
        due += step;
        uint64_t until = due + rand_r(&seed) % (2 * step), now = now_ns();
        if (until > now) usleep((until - now) / 1000);
        if (heard == grains) break;
    }
    assert(waitpid(child, &status, 0) == child && !status);
    assert(heard == grains);
    munmap(bridge, sizeof(*bridge));
}

static struct ps5_audio_format format(uint32_t rate, int channels, int bits, int encoding)
{
    struct ps5_audio_format result = { rate, channels, bits, channels * bits / 8, encoding, 0 };
    return result;
}
/* The strength of one frequency; 1.0 is a full-scale sine. */
static double strength(const float *samples, int count, double frequency, double rate)
{
    double a = 0, b = 0;
    for (int i = 0; i < count; i++)
    {
        double window = 1 - cos(2 * M_PI * i / count);
        a += window * samples[i] * cos(2 * M_PI * frequency * i / rate);
        b += window * samples[i] * sin(2 * M_PI * frequency * i / rate);
    }
    return 2 * sqrt(a * a + b * b) / count;
}
static int convert_tone(double frequency, uint32_t rate, float *out, int room)
{
    static struct ps5_audio_capture capture;
    struct ps5_audio_format to = format(rate, 1, 32, PS5_AUDIO_FLOAT);
    static int16_t in[16000];
    int done = 0;
    unsigned seed = 3;

    for (int i = 0; i < 16000; i++) in[i] = 16384 * sin(2 * M_PI * frequency * i / 16000);
    ps5_audio_capture_init(&capture, &to, 16000);
    /* In uneven pieces, with uneven room, as the driver calls it. */
    for (uint32_t at = 0; at < 16000;)
    {
        uint32_t count = 1 + rand_r(&seed) % 300, taken;
        if (count > 16000 - at) count = 16000 - at;
        taken = count;
        uint32_t limit = 1 + rand_r(&seed) % 500;
        if (limit > (uint32_t)(room - done)) limit = room - done;
        assert(limit);
        done += ps5_audio_capture_convert(&capture, in + at, &taken, (uint8_t *)(out + done), limit);
        assert(taken <= count);
        at += taken;
    }
    return done;
}

static void test_conversion(void)
{
    static float out[100000];
    static const uint32_t rates[] = { 8000, 16000, 22050, 32000, 44100, 48000, 96000 };

    for (unsigned i = 0; i < sizeof(rates) / sizeof(rates[0]); i++)
    {
        int count = convert_tone(1000, rates[i], out, 100000);
        assert(abs(count - (int)rates[i]) < 600);
        double level = strength(out, count, 1000, rates[i]);
        assert(level > 0.49 && level < 0.51);
    }
    /* A high voice sound stays; its mirror image above 8 kHz does not. */
    int count = convert_tone(6000, 48000, out, 100000);
    assert(strength(out, count, 6000, 48000) > 0.45);
    assert(strength(out, count, 10000, 48000) < 0.0025);
    /* 6 kHz cannot exist at 8 kHz: it must not come back as 2 kHz. */
    count = convert_tone(6000, 8000, out, 100000);
    assert(strength(out, count, 2000, 8000) < 0.0025);

    /* Every sample layout says the same. */
    static const int layouts[][2] = { { 8, PS5_AUDIO_PCM }, { 16, PS5_AUDIO_PCM }, { 24, PS5_AUDIO_PCM },
                                      { 32, PS5_AUDIO_PCM }, { 32, PS5_AUDIO_FLOAT } };
    static struct ps5_audio_capture capture;
    for (int channels = 1; channels <= 8; channels++)
        for (int i = 0; i < 5; i++)
        {
            struct ps5_audio_format to = format(48000, channels, layouts[i][0], layouts[i][1]);
            uint8_t frames[600 * 8 * 4 + 16];
            int16_t in[200];
            uint32_t taken = 200, bytes = to.bits / 8;

            for (int k = 0; k < 200; k++) in[k] = -8192;
            memset(frames, 0xa5, sizeof(frames));
            ps5_audio_capture_init(&capture, &to, 16000);
            uint32_t done = ps5_audio_capture_convert(&capture, in, &taken, frames, 590);
            assert(done == 590 && frames[done * to.block_align] == 0xa5);
            for (int c = 0; c < channels; c++)
            {
                const uint8_t *at = frames + (done - 1) * to.block_align + c * bytes;
                double value;
                float real;
                int32_t whole = 0;
                if (to.encoding == PS5_AUDIO_FLOAT) { memcpy(&real, at, 4); value = real; }
                else if (bytes == 1) value = (*at - 128) / 128.0;
                else { memcpy((uint8_t *)&whole + 4 - bytes, at, bytes); value = whole / 2147483648.0; }
                assert(fabs(value + 0.25) < 0.01);
            }
        }
    /* Silence without a source. */
    struct ps5_audio_format to = format(48000, 1, 32, PS5_AUDIO_FLOAT);
    uint32_t taken = 160;
    ps5_audio_capture_init(&capture, &to, 16000);
    count = ps5_audio_capture_convert(&capture, NULL, &taken, (uint8_t *)out, 1000);
    assert(taken == 160 && count >= 477 && count <= 481);
    for (int i = 0; i < count; i++) assert(!out[i]);
}

int main(void)
{
    test_playing();
    test_microphone();
    test_processes();
    test_conversion();
    puts("audio bridge: play, microphone, two processes, conversion PASS");
    return 0;
}

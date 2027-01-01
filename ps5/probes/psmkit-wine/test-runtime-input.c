/* Exercise the real bounded queue and native routing without console devices. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <setjmp.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
static int test_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
static int test_clock_gettime(clockid_t clock, struct timespec *now);
static int test_usleep(useconds_t usecs);
static FILE *test_voice_fopen(const char *, const char *);
#define fopen test_voice_fopen
#define clock_gettime test_clock_gettime
#define usleep test_usleep
#define pthread_create test_pthread_create
#include "runtime-input.c"
#include "pad-report.h"
#undef clock_gettime
#undef usleep
#undef fopen
#undef pthread_create

static int osk_calls, osk_open, vibration_calls, vibration_result;
static int open_diagnostic_pending, raw_diagnostic_pending, raw_diagnostic_calls;
static int aggregate_diagnostic_pending, testing_poll, poll_clock_calls;
static jmp_buf poll_done;
static int privilege_calls, phase_switch_calls;
static uint8_t motors[2];
static char logged_line[512];
static char logged_output[8192];
static const char *voice_test_setting;
static unsigned voice_setting_reads, voice_captures, voice_starts, voice_finishes, voice_discards;
static unsigned voice_warmup_requests;
static int voice_result_ready;
static struct pw_voice_result voice_result;
static char ime_initial_text[VOICE_TEXT_BYTES];
static int ime_show_result;
static int voice_fopen_errno = ENOENT;
static unsigned voice_setting_line_count, voice_hold_line_count;
static char voice_hold_line[512];
static const char *mouse_test_setting;
static unsigned mouse_setting_reads, input_start_calls;
static FILE *test_voice_fopen(const char *path, const char *mode)
{
    const char *text;
    assert(!strcmp(mode, "r"));
    if (!strcmp(path, "/data/forever/prefix/drive_c/wineps5-mouse.txt"))
    {
        mouse_setting_reads++;
        text = mouse_test_setting;
        if (!text) { errno = ENOENT; return NULL; }
    }
    else
    {
        assert(!strcmp(path, "/data/forever/prefix/drive_c/wineps5-voice.txt"));
        voice_setting_reads++;
        text = voice_test_setting;
        if (!text) { errno = voice_fopen_errno; return NULL; }
    }
    FILE *file = tmpfile();
    assert(file && fputs(text, file) >= 0);
    rewind(file);
    return file;
}
static int test_pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                               void *(*start)(void *), void *arg)
{
    (void)thread;
    assert(!attr && start == poll_devices && !arg);
    input_start_calls++;
    return EAGAIN; /* Exercise startup without creating an unbounded device worker. */
}
static int test_clock_gettime(clockid_t clock, struct timespec *now)
{
    if (!testing_poll) return clock_gettime(clock, now);
    assert(clock == CLOCK_MONOTONIC);
    *now = (struct timespec){.tv_sec = poll_clock_calls++ ? 10 : 0};
    return 0;
}
static int test_usleep(useconds_t usecs)
{
    if (!testing_poll) return usleep(usecs);
    assert(usecs == 4000);
    longjmp(poll_done, 1);
}
int input_open(int *status) { *status = 0; return 1; }
const char *input_describe(void) { return "host test"; }
int input_pad_handle(void) { return 7; }
static int pad_error_ready;
int input_take_pad_error(int *error) { *error = -5; return pad_error_ready && pad_error_ready--; }
unsigned input_keyboard_diagnostic_count(void) { return 1; }
void input_take_pad_order_stats(unsigned *multi, unsigned *reordered) { *multi = *reordered = 0; }
int input_take_keyboard_open_diagnostic(unsigned slot, struct input_keyboard_open_diagnostic *out)
{
    assert(!slot);
    if (!open_diagnostic_pending) return 0;
    open_diagnostic_pending = 0;
    *out = (struct input_keyboard_open_diagnostic){100, 77, 100, 1, 1};
    return 1;
}
int input_take_keyboard_diagnostics(unsigned index, struct input_keyboard_diagnostics *out)
{
    assert(!index);
    if (!aggregate_diagnostic_pending) return 0;
    aggregate_diagnostic_pending = 0;
    *out = (struct input_keyboard_diagnostics){
        .handle = 100, .user = 77, .device_index = 1, .param_null = 1,
        .reads = 10, .rc_nonzero = 2, .last_rc = -3, .connected = 8,
        .byte8_nonzero = 1, .last_byte8 = 0xa5, .length_nonzero = 4, .max_length = 2,
        .usage_nonzero = 11, .queue_reads = 12, .queue_errors = 3, .last_queue_rc = -4,
        .queue_records = 9, .queue_connected = 7, .queue_usage_nonzero = 6,
    };
    return 1;
}
int input_take_keyboard_activity(unsigned *index, unsigned *length)
{ (void)index; (void)length; return 0; }
int input_take_keyboard_raw_diagnostic(unsigned slot, unsigned source, unsigned *ordinal,
                                       int *handle, uint8_t state[INPUT_KEYBOARD_STATE_BYTES])
{
    assert(!slot);
    raw_diagnostic_calls++;
    if (source != INPUT_KEYBOARD_DIAGNOSTIC_STATE || !raw_diagnostic_pending) return 0;
    raw_diagnostic_pending = 0;
    *ordinal = 1;
    *handle = 100;
    for (unsigned i = 0; i < INPUT_KEYBOARD_STATE_BYTES; i++) state[i] = i;
    return 1;
}
int input_keyboard_set_process_privilege(void) { privilege_calls++; return 123; }
void input_keyboard_request_zero_param_phase(void) { phase_switch_calls++; }
static struct trigger_effect triggers;
static int trigger_calls, trigger_result, light_calls, motion_calls;
int scePadSetTriggerEffect(int handle, const struct trigger_effect *effect)
{
    assert(handle == 7);
    if (trigger_result >= 0) triggers = *effect;
    trigger_calls++;
    return trigger_result;
}
static uint8_t light[4];
int scePadSetLightBar(int handle, const void *value)
{
    assert(handle == 7);
    memcpy(light, value, sizeof(light));
    light_calls++;
    return 0;
}
int scePadSetMotionSensorState(int handle, int enabled) { motion_calls++; return handle == 7 && enabled ? 0 : -1; }
static int mode_calls, mode_result;
int scePadSetVibrationMode(int handle, int mode)
{
    assert(handle == 7 && mode == 2);
    mode_calls++;
    return mode_result;
}
int scePadSetVibration(int handle, const void *value)
{
    assert(handle == 7);
    if (vibration_result >= 0) memcpy(motors, value, sizeof(motors));
    vibration_calls++;
    return vibration_result;
}
void input_poll(void (*handler)(const struct input_event *, void *), void *context)
{ (void)handler; (void)context; }
int ime_start(int id) { assert(id == 1); osk_calls++; return 0; }
static int osk_left;
int ime_resume(int id, int left) { assert(id == 1); osk_calls++; osk_open = 1; osk_left = left; return 0; }
int ime_is_open(void) { return osk_open; }
int ime_show(int id, int show) { assert(id == 1 && !show); osk_calls++; osk_open = 0; return 0; }
int ime_poll(struct ime_edit *edit) { (void)edit; return 0; }
int ime_show_text(int id, const char *text)
{
    assert(id == 1);
    snprintf(ime_initial_text, sizeof(ime_initial_text), "%s", text);
    osk_calls++;
    if (ime_show_result) return ime_show_result;
    osk_open = 1; return 0;
}
size_t ime_copy_text(char *text, size_t size)
{
    int length = snprintf(text, size, "%s", ime_initial_text);
    assert(length >= 0 && (size_t)length < size);
    return length;
}
void pw_voice_capture(int id) { assert(id == 1); voice_captures++; }
void pw_voice_start(void) { voice_starts++; }
void pw_voice_finish(void) { voice_finishes++; }
void pw_voice_discard(void) { voice_discards++; }
void voice_overlay_vk_request_warmup(void) { voice_warmup_requests++; }
int pw_voice_poll(struct pw_voice_result *out)
{
    if (!voice_result_ready) return 0;
    *out = voice_result; voice_result_ready = 0; return 1;
}
void io_log(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(logged_line, sizeof(logged_line), format, args);
    va_end(args);
    if (strstr(logged_line, "voice setting path=") == logged_line) voice_setting_line_count++;
    if (strstr(logged_line, "voice hold enabled=") == logged_line)
    {
        voice_hold_line_count++;
        snprintf(voice_hold_line, sizeof(voice_hold_line), "%s", logged_line);
    }
    if (testing_poll)
    {
        size_t length = strlen(logged_output);
        int written = snprintf(logged_output + length, sizeof(logged_output) - length,
                               "%s\n", logged_line);
        assert(written >= 0 && (size_t)written < sizeof(logged_output) - length);
    }
}
static int text_events;
static void count_text(const struct pointer_event *pointer_event, void *context)
{
    (void)context;
    if (pointer_event->kind == POINTER_TEXT) text_events++;
}
static int escape_down, escape_up;
static void count_shortcuts(const struct pointer_event *pointer_event, void *context)
{
    (void)context;
    if (pointer_event->kind == POINTER_TEXT) text_events++;
    else if (pointer_event->kind == POINTER_KEY && pointer_event->code == 0x29)
    {
        if (pointer_event->down) escape_down++;
        else escape_up++;
    }
}
static int cursor_shown, cursor_open = 0;
static const uint32_t *shown_image;
static int shown_hotspot_x, shown_hotspot_y, shown_x, shown_y;
int wsi_videoout_cursor_set(const uint32_t *image, int hotspot_x, int hotspot_y)
{
    if (!cursor_open) return 1;
    shown_image = image;
    shown_hotspot_x = hotspot_x;
    shown_hotspot_y = hotspot_y;
    cursor_shown = 1;
    return 0;
}
int wsi_videoout_cursor_position(int x, int y, int space_width, int space_height)
{
    assert(space_width == PS5_DESKTOP_WIDTH && space_height == PS5_DESKTOP_HEIGHT);
    shown_x = x; shown_y = y;
    return 0;
}
int wsi_videoout_cursor_disable(void)
{
    if (!cursor_open) return 1;
    cursor_shown = 0;
    return 0;
}

static void test_keyboard_logging(void)
{
    pad_sample = (struct input_event){.kind = INPUT_PAD,
        .lx = 128, .ly = 128, .rx = 128, .ry = 128};
    open_diagnostic_pending = raw_diagnostic_pending = aggregate_diagnostic_pending = 1;
    atomic_store(&stat_queued, 7);
    atomic_store(&stat_read, 5);
    atomic_store(&stat_resets, 2);
    testing_poll = 1;
    if (!setjmp(poll_done)) poll_devices(NULL);
    testing_poll = 0;
    assert(!open_diagnostic_pending && !aggregate_diagnostic_pending);
    assert(raw_diagnostic_pending && !raw_diagnostic_calls);
    assert(strstr(logged_output, "title keyboard diagnostic=open slot=0 user=77 index=1"));
    assert(strstr(logged_output, "param=null rc=0x64 handle=0x64"));
    assert(strstr(logged_output, "title input window_s=10 queued=7 read=5 resets=2"));
    assert(strstr(logged_output, "privilege=pre calls=10 rc_nonzero=2"));
    assert(strstr(logged_output, "connected=8 byte8_nonzero=1 last_byte8=0xa5"));
    assert(strstr(logged_output, "length_nonzero=4 max_length=2 usage_nonzero=11"));
    assert(strstr(logged_output, "privilege=pre calls=12 errors=3"));
    assert(strstr(logged_output, "records=9 connected=7 usage_nonzero=6"));
    assert(strstr(logged_output, "diagnostic=privilege"));
    assert(!strstr(logged_output, "raw96"));
    assert(!strstr(logged_output, "bytes="));
    assert(!strstr(logged_output, "00010203"));
    assert(!strstr(logged_output, "5e5f"));
    assert(!strstr(logged_output, "usage="));
    assert(!strstr(logged_output, "modifiers="));
    atomic_store(&stat_queued, 0);
    atomic_store(&stat_read, 0);
}

static void *publish_cursor_shapes(void *unused)
{
    union {
        struct ps5_desktop_cursor_shape shape;
        unsigned char bytes[PS5_DESKTOP_MAX_MESSAGE];
    } message = {.shape = {.header = {PS5_DESKTOP_CURSOR_SHAPE, sizeof(message.shape) + 16},
        .width = 2, .height = 2, .hotspot_x = 1, .hotspot_y = 1, .visible = 1}};
    (void)unused;
    for (unsigned i = 0; i < 4096; i++)
    {
        for (unsigned pixel = 0; pixel < 4; pixel++) message.shape.pixels[pixel] = 0xff000000u | i;
        assert(pw_title_set_cursor(&message, message.shape.header.size));
    }
    return NULL;
}

static void test_cursor_shapes(void)
{
    static uint32_t slots[2 * CURSOR_SLOT_BYTES / sizeof(uint32_t)];
    union {
        struct ps5_desktop_cursor_shape shape;
        unsigned char bytes[PS5_DESKTOP_MAX_MESSAGE];
    } message = {.shape = {.header = {PS5_DESKTOP_CURSOR_SHAPE, 0},
        .width = 2, .height = 2, .hotspot_x = 1, .hotspot_y = 1, .visible = 1}};
    uint32_t *pixels = message.shape.pixels;
    uint64_t t = 1000000000000000ull;
    const uint32_t *first_image;
    cursor_image = slots;
    cursor_build_image(slots);
    cursor_open = 1;
    pointer_set_position(200, 300);
    pixels[0] = 0xffff0000; pixels[1] = 0xff00ff00;
    pixels[2] = 0xff0000ff; pixels[3] = 0xffffffff;
    message.shape.header.size = sizeof(message.shape) + 4 * sizeof(uint32_t);
    assert(pw_title_set_cursor(&message, message.shape.header.size));
    cursor_update(t);
    assert(cursor_shown && shown_hotspot_x == 2 && shown_hotspot_y == 2);
    assert(shown_x == 200 && shown_y == 300); /* position remains the click hotspot */
    /* The VideoOut cursor plane takes Windows ARGB unchanged (WoW's dumped
     * gauntlet has a red-brown cuff, which showed red only without a swap). */
    assert(shown_image[0] == 0xffff0000 && shown_image[1] == 0xffff0000);
    assert(shown_image[2] == 0xff00ff00 && shown_image[2 * 64] == 0xff0000ff);
    assert(!shown_image[4] && !shown_image[4 * 64]);
    first_image = shown_image;
    assert(pw_title_set_cursor(&message, message.shape.header.size));
    cursor_update(t);
    assert(shown_image == first_image); /* republishing identical pixels needs no plane write */
    pixels[0] = 0xff123456;
    assert(pw_title_set_cursor(&message, message.shape.header.size));
    assert(first_image[0] == 0xffff0000); /* receiver cannot touch live direct memory */
    cursor_open = 0;
    cursor_update(t + 1);
    assert(shown_image == first_image && first_image[0] == 0xffff0000);
    cursor_open = 1;
    cursor_update(t + 1);
    assert(shown_image != first_image && shown_image[0] == 0xff123456);
    pixels[0] = 0xffabcdef;
    assert(pw_title_set_cursor(&message, message.shape.header.size));
    cursor_update(t + 2);
    assert(shown_image == first_image && shown_image[0] == 0xffabcdef);
    /* Clamp the integer scale, not the image edges or the hotspot. */
    message.shape.width = 33; message.shape.height = 64;
    message.shape.hotspot_x = 32; message.shape.hotspot_y = 63;
    message.shape.header.size = sizeof(message.shape) + 33 * 64 * 4;
    for (unsigned i = 0; i < 33 * 64; i++) pixels[i] = 0xff000000u | i;
    assert(pw_title_set_cursor(&message, message.shape.header.size));
    cursor_update(t + 3);
    assert(shown_hotspot_x == 32 && shown_hotspot_y == 63);
    assert(shown_image[63 * 64 + 32] == pixels[33 * 64 - 1]);
    assert(!shown_image[33]);
    assert(!pw_title_set_cursor(&message, message.shape.header.size - 1));
    message.shape.width = 65;
    assert(!pw_title_set_cursor(&message, message.shape.header.size));
    message.shape.width = 33;
    message.shape.header.type = 0xf000;
    assert(!pw_title_set_cursor(&message, message.shape.header.size));
    message.shape = (struct ps5_desktop_cursor_shape){.header = {PS5_DESKTOP_CURSOR_SHAPE, sizeof(message.shape)}};
    assert(pw_title_set_cursor(&message, sizeof(message.shape)));
    cursor_update(t + 4);
    assert(!cursor_shown);
    pointer_set_position(201, 300);
    cursor_update(t + 5);
    assert(!cursor_shown); /* motion cannot override app hide / mouselook */
    message.shape = (struct ps5_desktop_cursor_shape){
        .header = {PS5_DESKTOP_CURSOR_SHAPE, sizeof(message.shape) + 4},
        .width = 1, .height = 1, .visible = 1};
    assert(pw_title_set_cursor(&message, message.shape.header.size));
    cursor_update(t + 6);
    assert(cursor_shown);
    cursor_update(t + 3000006);
    assert(!cursor_shown); /* shape changes preserve the idle protection */
    pointer_set_position(202, 300);
    cursor_update(t + 3000007);
    assert(cursor_shown);
    {
        pthread_t publisher;
        message.shape = (struct ps5_desktop_cursor_shape){
            .header = {PS5_DESKTOP_CURSOR_SHAPE, sizeof(message.shape) + 16},
            .width = 2, .height = 2, .hotspot_x = 1, .hotspot_y = 1, .visible = 1};
        for (unsigned i = 0; i < 4; i++) pixels[i] = 0xff000000u;
        assert(pw_title_set_cursor(&message, message.shape.header.size));
        assert(!pthread_create(&publisher, NULL, publish_cursor_shapes, NULL));
        for (unsigned i = 0; i < 4096; i++)
        {
            cursor_update(t + 3000008 + i);
            assert(shown_hotspot_x == 2 && shown_hotspot_y == 2);
            for (unsigned y = 0; y < 4; y++)
                for (unsigned x = 0; x < 4; x++)
                    assert(shown_image[y * 64 + x] == shown_image[0]);
            assert(!shown_image[4]);
        }
        assert(!pthread_join(publisher, NULL));
        cursor_update(t + 3005000);
        assert(shown_image[0] == (0xff000000u | 4095));
    }
    cursor_image = NULL;
}

static void expect_voice(unsigned flags, unsigned erase, const char *value)
{
    union ps5_title_input event;
    uint16_t expected[VOICE_TEXT_UNITS];
    unsigned length = voice_utf16(value, expected, VOICE_TEXT_UNITS);
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    assert(event.header.type == PS5_DESKTOP_VOICE_EDIT);
    struct ps5_desktop_voice_edit *edit = (void *)&event;
    assert(edit->flags == flags && edit->erase == erase && edit->length == length);
    assert(!memcmp(edit->text, expected, length * sizeof(*expected)));
}
static void expect_mouse(unsigned kind, unsigned button, int down, int x, int y, int wheel)
{
    union ps5_title_input event;
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    assert(event.header.type == PS5_DESKTOP_MOUSE);
    assert(event.mouse.kind == (kind | PS5_TITLE_MOUSE_RELATIVE));
    if (kind == PS5_DESKTOP_MOUSE_BUTTON)
        assert(event.mouse.button == button && (int)event.mouse.down == down);
    if (kind == PS5_DESKTOP_MOUSE_MOVE) assert(event.mouse.x == x && event.mouse.y == y);
    if (kind == PS5_DESKTOP_MOUSE_WHEEL) assert(!event.mouse.wheel_x && event.mouse.wheel_y == wheel);
}
static void expect_no_input(void)
{
    union ps5_title_input event;
    assert(!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
}

static void test_voice_routing(void)
{
    const unsigned chord = PAD_L3 | PAD_R3;
    struct input_event pad = {.kind = INPUT_PAD, .connected = 1, .code = chord,
        .lx = 128, .ly = 128, .rx = 128, .ry = 128};
    union ps5_title_input event;
    uint64_t now = input_now_us() + 400000000;
    while (pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0)) {}
    pointer_init(PS5_DESKTOP_WIDTH, PS5_DESKTOP_HEIGHT);
    user = 1;
    voice_hold = (struct voice_hold){0};
    voice_pending = (struct voice_pending){0};
    voice_setting_logged = 0;
    voice_setting_line_count = voice_hold_line_count = 0;
    voice_test_setting = "voice=on";
    osk_open = 0;
    unsigned reads = voice_setting_reads, captures = voice_captures, discards = voice_discards;
    unsigned warmups = voice_warmup_requests;
    int osk_before = osk_calls;
    route_pad(&pad, now, NULL);
    assert(voice_captures == captures + 1 && voice_setting_reads == reads + 1);
    assert(voice_warmup_requests == warmups + 1); /* Warm during deferral, not at visibility. */
    assert(!pw_title_voice_overlay()); /* Deferring a press is not recording. */
    assert(voice_setting_line_count == 1 && voice_setting_rc == 0);
    assert(strstr(logged_line, "voice setting path=/data/forever/prefix/drive_c/wineps5-voice.txt rc=0"));
    expect_no_input();
    route_pad(&pad, now + 380000, NULL);
    assert(!voice_starts && !pw_title_voice_overlay());
    /* A 380 ms tap whose debounced release lands after 400 ms. */
    pad.code = 0;
    route_pad(&pad, now + 380000, NULL);
    route_pad(&pad, now + 410000, NULL);
    assert(!voice_starts && osk_calls == osk_before);
    route_pad(&pad, now + 420000, NULL);
    assert(!voice_starts && !voice_finishes && voice_discards == discards + 1);
    assert(osk_calls == osk_before + 1 && osk_open);
    assert(voice_hold_line_count == 1);
    assert(!strcmp(voice_hold_line, "voice hold enabled=1 result=tap held_ms=380 max_move=0 setting_rc=0"));
    assert(!strcmp(logged_line, "title pad chord action=osk"));
    expect_no_input();
    osk_open = 0;
    /* Holding records; the touchpad still moves the cursor. */
    pad.code = chord;
    route_pad(&pad, now + 500000, NULL);
    route_pad(&pad, now + 900000, NULL);
    assert(voice_starts == 1);
    unsigned overlay_session = pw_title_voice_overlay();
    assert(overlay_session);
    int calls_before_voice = vibration_calls;
    voice_tick(now + 900000);
    assert(vibration_calls == calls_before_voice + 1 && motors[0] == 70 && motors[1] == 70);
    expect_voice(PS5_DESKTOP_VOICE_ENTER_BEFORE, 0, "");
    pad.touches = 1; pad.touch_id = 4; pad.touch_x = pad.touch_y = 100;
    route_pad(&pad, now + 950000, NULL);
    pad.touch_x = 118; /* 8 of the 18 units are the resting radius */
    route_pad(&pad, now + 951000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_MOVE, 0, 0, 20, 0, 0);
    pad.touches = 0;
    route_pad(&pad, now + 951500, NULL);
    /* A one-sample chord flicker does not end the recording. */
    pad.code = PAD_L3;
    route_pad(&pad, now + 952000, NULL);
    pad.code = chord;
    route_pad(&pad, now + 953000, NULL);
    assert(voice_hold.phase == VOICE_RECORDING);
    expect_no_input();
    assert(pw_title_voice_overlay() == overlay_session);
    assert(voice_setting_line_count == 1); /* First-press path log is lifetime-once. */
    voice_result = (struct pw_voice_result){.text = "hello"};
    voice_result_ready = 1; voice_tick(now + 901000);
    expect_voice(0, 0, "hello");
    /* Saturation and lock contention retain the desired edit and mirror.
     * Hardware queue overflow/reset cannot evict any admitted voice batch. */
    union ps5_title_input empty;
    struct ps5_desktop_voice_edit *batch = (void *)&empty;
    memset(batch, 0, sizeof(*batch));
    batch->header = (struct ps5_desktop_header){PS5_DESKTOP_VOICE_EDIT, sizeof(*batch)};
    for (unsigned i = 0; i < VOICE_QUEUE_SIZE; i++) assert(voice_admit(batch));
    voice_result = (struct pw_voice_result){.text = "helloworld"};
    voice_result_ready = 1; voice_tick(now + 902000);
    assert(voice_dirty && voice_typed_length == 5 && voice_count == VOICE_QUEUE_SIZE);
    struct ps5_desktop_key hardware = {{PS5_DESKTOP_KEY, sizeof(hardware)}, 4, 1, 0};
    for (unsigned i = 0; i <= INPUT_QUEUE_SIZE; i++) enqueue(&hardware);
    assert(voice_count == VOICE_QUEUE_SIZE);
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0) && event.header.type == PS5_TITLE_INPUT_RESET);
    expect_voice(0, 0, "");
    pthread_mutex_lock(&input_lock);
    voice_tick(now + 903000);
    assert(voice_dirty && voice_typed_length == 5);
    pthread_mutex_unlock(&input_lock);
    voice_tick(now + 904000);
    assert(!voice_dirty && voice_typed_length == 10);
    for (unsigned i = 1; i < VOICE_QUEUE_SIZE; i++) expect_voice(0, 0, "");
    expect_voice(0, 0, "world");
    while (pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0)) {}
    osk_before = osk_calls;
    /* R1 on the physical release edge, before debounce or final text. */
    pad.code = PAD_R1; route_pad(&pad, now + 1000000, NULL);
    assert(!voice_finishes && pw_title_voice_overlay());
    assert(voice_pending.swallowed == PAD_R1 && !voice_pending.active);
    voice_tick(now + 1000000);
    expect_voice(PS5_DESKTOP_VOICE_ESCAPE_BEFORE | PS5_DESKTOP_VOICE_ENTER_BEFORE, 0, "/y helloworld");
    pad.code = 0; route_pad(&pad, now + 1020000, NULL);
    route_pad(&pad, now + 1040000, NULL);
    assert(voice_finishes == 1);
    assert(osk_calls == osk_before);
    assert(!strcmp(voice_hold_line, "voice hold enabled=1 result=record held_ms=500 max_move=0 setting_rc=0"));
    assert(!pw_title_voice_overlay()); /* Release hides before final text admission. */
    /* A second press coincides with the final correction. Backpressure
     * must preserve both, and holding the button must not cycle twice. */
    pad.code = PAD_R1; route_pad(&pad, now + 1041000, NULL);
    voice_result = (struct pw_voice_result){.final = 1, .text = "help"};
    voice_result_ready = 1;
    pthread_mutex_lock(&input_lock);
    voice_tick(now + 1041000);
    pthread_mutex_unlock(&input_lock);
    assert(voice_dirty && voice_retype && !voice_pending.active);
    route_pad(&pad, now + 1041100, NULL);
    voice_tick(now + 1041100);
    expect_voice(PS5_DESKTOP_VOICE_ESCAPE_BEFORE | PS5_DESKTOP_VOICE_ENTER_BEFORE, 0, "/p help");
    assert(voice_pending.active && !strcmp(voice_prefix(voice_pending.prefix), "/p"));
    route_pad(&pad, now + 1041200, NULL);
    voice_tick(now + 1041200);
    expect_no_input();
    assert(!pw_title_voice_overlay()); /* Pending text is never a visible cue. */
    pad.code = PAD_L1; route_pad(&pad, now + 1042000, NULL);
    voice_tick(now + 1042000);
    expect_voice(PS5_DESKTOP_VOICE_ESCAPE_BEFORE | PS5_DESKTOP_VOICE_ENTER_BEFORE, 0, "/y help");
    ime_show_result = -1;
    pad.code = PAD_SQUARE; route_pad(&pad, now + 1043000, NULL);
    voice_tick(now + 1043000);
    assert(!voice_ime && !osk_open && voice_pending.active && !strcmp(voice_prefix(voice_pending.prefix), "/y"));
    pad.code = 0; route_pad(&pad, now + 1043100, NULL);
    ime_show_result = 0;
    pad.code = PAD_SQUARE; route_pad(&pad, now + 1043200, NULL);
    voice_tick(now + 1043200);
    assert(voice_ime && osk_open && !strcmp(ime_initial_text, "/y help"));
    struct ime_edit capacity_edit = {.length = VOICE_TEXT_UNITS};
    memset(ime_initial_text, 'a', VOICE_TEXT_UNITS);
    assert(!pw_title_voice_overlay());
    ime_initial_text[VOICE_TEXT_UNITS] = 0;
    route_ime(&capacity_edit); voice_tick(now + 1043300);
    expect_voice(0, 7, ime_initial_text);
    assert(voice_typed_length == VOICE_TEXT_UNITS);
    memcpy(ime_initial_text + VOICE_TEXT_UNITS - 2, "\xf0\x9f\x98\x80", 5);
    route_ime(&capacity_edit); voice_tick(now + 1043400);
    expect_voice(0, 2, "\xf0\x9f\x98\x80");
    assert(voice_typed_length == VOICE_TEXT_UNITS && voice_typed[511] == 0xde00);
    strcpy(ime_initial_text, "/y help");
    route_ime(&capacity_edit); voice_tick(now + 1043500);
    expect_voice(0, 511, "/y help");
    strcpy(ime_initial_text, "/y hel!");
    struct ime_edit edit = {.erase = 1, .length = 1, .text = {'!'}, .enter = 1};
    route_ime(&edit); voice_tick(now + 1044000);
    expect_voice(PS5_DESKTOP_VOICE_ENTER_AFTER, 1, "!");
    assert(!voice_chat_open && !voice_ime);
    osk_open = 0;
    pad.code = 0; route_pad(&pad, now + 1100000, NULL);
    pad.code = chord; route_pad(&pad, now + 1200000, NULL);
    /* Select on the very first listening sample. Do not send Escape
     * before the initial Enter, or leak a held shoulder after cancellation. */
    pad.code |= PAD_L1;
    route_pad(&pad, now + 1600000, NULL); voice_tick(now + 1600000);
    expect_voice(PS5_DESKTOP_VOICE_ENTER_BEFORE, 0, "/s "); /* Back from the sent /y. */
    voice_result = (struct pw_voice_result){.final = 1, .muted = 1};
    voice_result_ready = 1; voice_tick(now + 1601000);
    expect_voice(PS5_DESKTOP_VOICE_ESCAPE_AFTER, 0, "");
    assert(!voice_pending.active && !voice_chat_open && voice_pulses == 3);
    assert(!voice_pending.listening && voice_pending.swallowed == PAD_L1);
    assert(!pw_title_voice_overlay()); /* A failed/muted session does not leave the cue visible. */
    pad.code = 0; route_pad(&pad, now + 1700000, NULL);
    route_pad(&pad, now + 1740000, NULL);
    /* A physical key takes over a live draft: no stale voice mutation or
     * Escape is allowed to clobber the user's text, including queued edits. */
    pad.code = chord; route_pad(&pad, now + 1800000, NULL);
    route_pad(&pad, now + 2200000, NULL); voice_tick(now + 2200000);
    /* A cancelled /s does not replace the last sent channel. */
    expect_voice(PS5_DESKTOP_VOICE_ENTER_BEFORE, 0, "/y ");
    voice_result = (struct pw_voice_result){.text = "hello"};
    voice_result_ready = 1; voice_tick(now + 2201000);
    assert(voice_count == 1);
    struct input_event key = {.kind = INPUT_KEY, .code = 0x2a, .down = 1};
    on_input(&key, NULL);
    assert(!voice_chat_open && !voice_pending.active);
    assert(!pw_title_voice_overlay()); /* Physical keyboard takeover hides immediately. */
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    assert(event.header.type == PS5_DESKTOP_KEY && event.key.usage == 0x2a);
    expect_no_input();
    key.down = 0; on_input(&key, NULL);
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0) && !event.key.down);
    osk_before = osk_calls;
    pad.code = 0; route_pad(&pad, now + 2300000, NULL);
    route_pad(&pad, now + 2340000, NULL);
    assert(osk_calls == osk_before);
    /* With voice on, a touchpad press is still an immediate left click. */
    reads = voice_setting_reads; captures = voice_captures;
    pad.touches = 1; pad.touch_id = 7; pad.touch_x = pad.touch_y = 100;
    pad.code = PAD_TOUCHPAD; route_pad(&pad, now + 2400000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_LEFT, 1, 0, 0, 0);
    pad.touch_x = 181; route_pad(&pad, now + 2500000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_MOVE, 0, 0, 122, 0, 0); /* 81 units less the press slack */
    pad.code = 0; pad.touches = 0; route_pad(&pad, now + 2501000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_LEFT, 0, 0, 0, 0);
    expect_no_input();
    assert(voice_setting_reads == reads && voice_captures == captures);
    /* Voice disabled: a long chord hold still opens the keyboard. */
    voice_test_setting = "voice=off";
    unsigned starts = voice_starts;
    osk_before = osk_calls;
    pad.code = chord; route_pad(&pad, now + 2600000, NULL);
    route_pad(&pad, now + 3600000, NULL);
    assert(voice_starts == starts && voice_captures == captures);
    pad.code = 0; route_pad(&pad, now + 3600000, NULL);
    route_pad(&pad, now + 3640000, NULL);
    assert(osk_calls == osk_before + 1);
    assert(!strcmp(voice_hold_line, "voice hold enabled=0 result=passthrough held_ms=1000 max_move=0 setting_rc=0"));
    osk_open = 0; voice_test_setting = NULL;
    /* The errno diagnostics distinguish a game-parent open failure from
     * a valid voice=off file, without exposing any setting file content. */
    voice_setting_logged = 0;
    voice_fopen_errno = EACCES;
    pad.code = chord; route_pad(&pad, now + 3700000, NULL);
    assert(voice_setting_rc == EACCES && voice_setting_line_count == 2);
    assert(strstr(logged_line, "voice setting path="));
    pad.code = 0; route_pad(&pad, now + 3701000, NULL);
    route_pad(&pad, now + 3741000, NULL);
    assert(osk_calls == osk_before + 2);
    assert(strstr(voice_hold_line, "voice hold enabled=0 result=passthrough held_ms=1 max_move=0 setting_rc="));
    osk_open = 0;
    expect_no_input();
    int setting_rc = -1;
    voice_fopen_errno = ENOENT;
    assert(!voice_enabled(&setting_rc) && setting_rc == ENOENT);
}

/* Records `text` from an idle controller; the chord is down for 0.5 s. */
static void voice_say(const char *text, uint64_t now)
{
    struct input_event pad = {.kind = INPUT_PAD, .connected = 1, .code = PAD_L3 | PAD_R3,
        .lx = 128, .ly = 128, .rx = 128, .ry = 128};
    route_pad(&pad, now, NULL);
    route_pad(&pad, now + 400000, NULL); voice_tick(now + 400000);
    pad.code = 0; route_pad(&pad, now + 500000, NULL);
    route_pad(&pad, now + 540000, NULL);
    voice_result = (struct pw_voice_result){.final = 1};
    snprintf(voice_result.text, sizeof(voice_result.text), "%s", text);
    voice_result_ready = 1; voice_tick(now + 600000);
    assert(voice_pending.active);
}

static void voice_press(unsigned button, uint64_t now)
{
    struct input_event pad = {.kind = INPUT_PAD, .connected = 1, .code = button,
        .lx = 128, .ly = 128, .rx = 128, .ry = 128};
    route_pad(&pad, now, NULL); voice_tick(now);
    pad.code = 0; route_pad(&pad, now + 50000, NULL); voice_tick(now + 50000);
}

/* A whisper the player opened stays a whisper. Recordings that open the chat
 * start where the last message went: a channel sent by voice, else WoW's own. */
static void test_voice_in_box(void)
{
    const unsigned again = PS5_DESKTOP_VOICE_ESCAPE_BEFORE | PS5_DESKTOP_VOICE_ENTER_BEFORE;
    union ps5_title_input event;
    uint64_t now = input_now_us() + 600000000;
    unsigned party = 0;
    struct input_event pad = {.kind = INPUT_PAD, .connected = 1,
        .lx = 128, .ly = 128, .rx = 128, .ry = 128};
    while (strcmp(voice_prefix(party), "/p")) party++;
    while (pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0)) {}
    voice_test_setting = "voice=on";
    voice_pending = (struct voice_pending){.sent = party};
    voice_chat_open = 0; osk_open = 0;
    pw_title_text_input(0, 1);
    /* Nothing selected: the chat opens on the last sent channel. */
    voice_say("one", now);
    expect_voice(PS5_DESKTOP_VOICE_ENTER_BEFORE, 0, "/p ");
    expect_voice(0, 0, "one");
    voice_press(PAD_CROSS, now + 1000000);
    expect_voice(PS5_DESKTOP_VOICE_ENTER_AFTER, 0, "");
    /* A selected box: no Enter, no channel. */
    now += 10000000;
    pw_title_text_input(1, 1);
    voice_say("two", now);
    expect_voice(0, 0, "two");
    expect_no_input();
    /* Said again before sending: only the spoken text goes. */
    voice_say("three", now + 2000000);
    expect_voice(0, 3, "");
    expect_voice(0, 0, "three");
    /* Square edits the text alone. */
    voice_press(PAD_SQUARE, now + 3000000);
    assert(voice_ime && !strcmp(ime_initial_text, "three"));
    struct ime_edit edit = {.enter = 1};
    route_ime(&edit); voice_tick(now + 3200000);
    expect_voice(PS5_DESKTOP_VOICE_ENTER_AFTER, 0, "");
    osk_open = 0;
    /* The whisper was last: WoW opens the chat on it again. */
    assert(!voice_pending.sent);
    now += 10000000;
    pw_title_text_input(0, 1);
    voice_say("more", now);
    expect_voice(PS5_DESKTOP_VOICE_ENTER_BEFORE, 0, "");
    expect_voice(0, 0, "more");
    voice_press(PAD_CIRCLE, now + 1000000);
    expect_voice(PS5_DESKTOP_VOICE_ESCAPE_AFTER, 0, "");
    /* L1 and R1 still choose a channel; one that isn't sent is forgotten. */
    voice_pending.sent = party;
    pw_title_text_input(1, 1);
    now += 10000000;
    voice_say("four", now);
    expect_voice(0, 0, "four");
    voice_press(PAD_R1, now + 1000000);
    expect_voice(again, 0, "/y four");
    voice_press(PAD_L1, now + 1200000);
    expect_voice(again, 0, "/s four");
    voice_say("five", now + 2000000);
    expect_voice(again, 0, "/p ");
    expect_voice(0, 0, "five");
    voice_press(PAD_CIRCLE, now + 3000000);
    expect_voice(PS5_DESKTOP_VOICE_ESCAPE_AFTER, 0, "");
    /* An unsent text in one box is not erased from the next one. */
    now += 10000000;
    pw_title_text_input(0, 1); pw_title_text_input(1, 1); text_focus_at = now;
    voice_say("six", now);
    expect_voice(0, 0, "six");
    pw_title_text_input(0, 1); pw_title_text_input(1, 1); text_focus_at = now + 1500000;
    voice_say("seven", now + 2000000);
    expect_voice(0, 0, "seven");
    /* With the queue full, the erase waits and nothing is lost or doubled. */
    union ps5_title_input empty;
    struct ps5_desktop_voice_edit *batch = (void *)&empty;
    memset(batch, 0, sizeof(*batch));
    batch->header = (struct ps5_desktop_header){PS5_DESKTOP_VOICE_EDIT, sizeof(*batch)};
    for (unsigned i = 0; i < VOICE_QUEUE_SIZE; i++) assert(voice_admit(batch));
    pad.code = PAD_L3 | PAD_R3; route_pad(&pad, now + 4000000, NULL);
    route_pad(&pad, now + 4400000, NULL); voice_tick(now + 4400000);
    voice_result = (struct pw_voice_result){.text = "seventy"};
    voice_result_ready = 1; voice_tick(now + 4500000);
    for (unsigned i = 0; i < VOICE_QUEUE_SIZE; i++) expect_voice(0, 0, "");
    voice_tick(now + 4510000);
    expect_voice(0, 0, "ty");
    /* Nothing understood, or the controller gone: the whisper stays open. */
    voice_result = (struct pw_voice_result){.final = 1, .muted = 1};
    voice_result_ready = 1; voice_tick(now + 4600000);
    expect_voice(0, 7, "");
    assert(!voice_chat_open && !voice_pending.active);
    pad.code = 0; route_pad(&pad, now + 4700000, NULL);
    route_pad(&pad, now + 4740000, NULL);
    expect_no_input();
    pad.code = PAD_L3 | PAD_R3; route_pad(&pad, now + 5000000, NULL);
    route_pad(&pad, now + 5400000, NULL); voice_tick(now + 5400000);
    voice_result = (struct pw_voice_result){.text = "eight"};
    voice_result_ready = 1; voice_tick(now + 5500000);
    expect_voice(0, 0, "eight");
    pad.connected = 0; pad.code = 0; route_pad(&pad, now + 5600000, NULL); voice_tick(now + 5600000);
    expect_voice(0, 5, "");
    assert(!voice_chat_open);
    pad.connected = 1; route_pad(&pad, now + 5700000, NULL);
    /* A channel chosen from the box is sent and remembered. */
    now += 10000000;
    voice_say("nine", now);
    expect_voice(0, 0, "nine");
    voice_press(PAD_R1, now + 1000000);
    expect_voice(again, 0, "/y nine");
    voice_press(PAD_CROSS, now + 1200000);
    expect_voice(PS5_DESKTOP_VOICE_ENTER_AFTER, 0, "");
    /* A failure after the player went to another box touches neither, also
     * when they go while the erase is waiting for room in the queue. */
    for (unsigned waiting = 0; waiting < 2; waiting++)
    {
        now += 10000000;
        pad.code = PAD_L3 | PAD_R3; route_pad(&pad, now, NULL);
        route_pad(&pad, now + 400000, NULL); voice_tick(now + 400000);
        voice_result = (struct pw_voice_result){.text = "ten"};
        voice_result_ready = 1; voice_tick(now + 450000);
        expect_voice(0, 0, "ten");
        voice_result = (struct pw_voice_result){.failed = 1};
        voice_result_ready = 1;
        if (waiting)
        {
            pthread_mutex_lock(&input_lock);
            voice_tick(now + 460000);
            pthread_mutex_unlock(&input_lock);
            assert(voice_chat_open);
        }
        pw_title_text_input(0, 1); pw_title_text_input(1, 1); text_focus_at = now + 470000;
        voice_tick(now + 480000);
        expect_no_input();
        assert(!voice_chat_open);
        pad.code = 0; route_pad(&pad, now + 500000, NULL);
        route_pad(&pad, now + 540000, NULL);
    }
    /* The box is gone: the last sent channel again. */
    now += 10000000;
    pw_title_text_input(0, 1);
    voice_say("seven", now);
    expect_voice(PS5_DESKTOP_VOICE_ENTER_BEFORE, 0, "/y ");
    expect_voice(0, 0, "seven");
    voice_press(PAD_CIRCLE, now + 1000000);
    expect_voice(PS5_DESKTOP_VOICE_ESCAPE_AFTER, 0, "");
    expect_no_input();
    /* Messages sent without voice count too: Cross or Enter in WoW's box, or
     * Enter on the PS5 keyboard. Cross elsewhere, or to type a letter, doesn't. */
    now += 10000000;
    voice_pending.sent = party;
    voice_press(PAD_CROSS, now);
    assert(voice_pending.sent == party);
    pw_title_text_input(1, 1);
    osk_open = 1;
    voice_press(PAD_CROSS, now + 1000000);
    assert(voice_pending.sent == party);
    osk_open = 0;
    voice_press(PAD_CROSS, now + 2000000);
    assert(!voice_pending.sent);
    voice_pending.sent = party;
    struct input_event key = {.kind = INPUT_KEY, .code = 0x28, .down = 1};
    on_input(&key, NULL);
    assert(!voice_pending.sent);
    key.down = 0; on_input(&key, NULL);
    voice_pending.sent = party;
    /* The keyboard's text can still hold an older message. */
    strcpy(ime_initial_text, "/p hello");
    route_ime(&edit);
    assert(!voice_pending.sent);
    /* Enter on a USB keyboard sends a spoken draft too. */
    while (pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0)) {}
    now += 10000000;
    voice_say("draft", now);
    voice_pending.sent = party;
    key.down = 1; on_input(&key, NULL);
    assert(!voice_chat_open && !voice_pending.sent);
    key.down = 0; on_input(&key, NULL);
    pw_title_text_input(0, 1);
    while (pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0)) {}
    keyboard_typed = 0;
    atomic_store(&text_focus_managed, 0);
    voice_pending = (struct voice_pending){0};
    voice_test_setting = NULL;
}

static void test_touchpad_gestures(void)
{
    struct input_event pad = {.kind = INPUT_PAD, .connected = 1,
        .lx = 128, .ly = 128, .rx = 128, .ry = 128};
    union ps5_title_input event;
    uint64_t now = input_now_us() + 900000000;
    while (pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0)) {}
    pointer_init(PS5_DESKTOP_WIDTH, PS5_DESKTOP_HEIGHT);
    voice_test_setting = "voice=on";
    unsigned reads = voice_setting_reads;
    touch_active = 0; touch_session.active = 0; memset(&touch_follow, 0, sizeof(touch_follow));

    /* Two-finger tap with a staggered landing and lift. */
    pad.touches = 1; pad.touch_id = 1; pad.touch_x = 500; pad.touch_y = 400;
    route_pad(&pad, now, NULL);
    pad.touches = 2; pad.touch_x = 503; pad.touch_y = 402;
    route_pad(&pad, now + 10000, NULL);
    route_pad(&pad, now + 10000, NULL);
    pad.touches = 1; pad.touch_id = 2; pad.touch_x = 700;
    route_pad(&pad, now + 110000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_RIGHT, 1, 0, 0, 0);
    expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_RIGHT, 0, 0, 0, 0);
    expect_no_input();
    pad.touch_x = 706; route_pad(&pad, now + 115000, NULL);
    expect_no_input();
    pad.touches = 0;
    route_pad(&pad, now + 120000, NULL);
    route_pad(&pad, now + 130000, NULL);
    expect_no_input();

    /* Second-finger tap beside a resting finger. */
    pad.touches = 1; pad.touch_id = 10; pad.touch_x = 500; pad.touch_y = 400;
    route_pad(&pad, now + 600000, NULL);
    pad.touch_x = 560; route_pad(&pad, now + 650000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_MOVE, 0, 0, 104, 0, 0); /* 8 units of slack */
    pad.touch_x = 600; route_pad(&pad, now + 1000000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_MOVE, 0, 0, 80, 0, 0);
    pad.touches = 2; pad.touch_x = 601;
    route_pad(&pad, now + 1100000, NULL);
    expect_no_input();
    pad.touches = 1; pad.touch_x = 602;
    route_pad(&pad, now + 1200000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_RIGHT, 1, 0, 0, 0);
    expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_RIGHT, 0, 0, 0, 0);
    expect_no_input();
    pad.touch_x = 610; route_pad(&pad, now + 1250000, NULL);
    expect_no_input();
    pad.touch_x = 620; route_pad(&pad, now + 1300000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_MOVE, 0, 0, 4, 0, 0);
    /* A second-finger touch longer than a tap is not a click. */
    pad.touches = 2; route_pad(&pad, now + 1400000, NULL);
    pad.touches = 1; route_pad(&pad, now + 1400000 + TOUCH_TAP_US + 1, NULL);
    pad.touches = 0; route_pad(&pad, now + 1800000, NULL);
    expect_no_input();

    /* A one-finger tap does nothing: only a press clicks. */
    pad.touches = 1; pad.touch_id = 3; pad.touch_x = 500; pad.touch_y = 400;
    route_pad(&pad, now + 1850000, NULL);
    pad.touches = 0; route_pad(&pad, now + 1860000, NULL);
    expect_no_input();

    /* A two-finger rest longer than a tap is not a click. */
    pad.touches = 2; pad.touch_id = 4;
    route_pad(&pad, now + 1900000, NULL);
    pad.touches = 0; route_pad(&pad, now + 1900000 + TOUCH_TAP_US + 1, NULL);
    expect_no_input();

    /* Two fingers moving more than the tap slop, short of a detent: neither. */
    pad.touches = 2; pad.touch_id = 5; pad.touch_x = 500; pad.touch_y = 400;
    route_pad(&pad, now + 3000000, NULL);
    pad.touch_x = 545;
    route_pad(&pad, now + 3010000, NULL);
    pad.touches = 0; route_pad(&pad, now + 3050000, NULL);
    expect_no_input();

    /* Two-finger swipe: fingers moving up scroll down. */
    pad.touches = 2; pad.touch_id = 6; pad.touch_x = 500; pad.touch_y = 600;
    route_pad(&pad, now + 4000000, NULL);
    pad.touch_y = 560; route_pad(&pad, now + 4010000, NULL);
    expect_no_input();
    pad.touch_y = 470; route_pad(&pad, now + 4020000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_WHEEL, 0, 0, 0, 0, -120);
    expect_mouse(PS5_DESKTOP_MOUSE_WHEEL, 0, 0, 0, 0, -120);
    expect_no_input();
    pad.touch_y = 520; route_pad(&pad, now + 4030000, NULL);
    expect_no_input();
    pad.touch_y = 540; route_pad(&pad, now + 4040000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_WHEEL, 0, 0, 0, 0, 120);
    /* The finger left behind does not move the cursor; no tap on lift. */
    pad.touches = 1; pad.touch_x = 600; route_pad(&pad, now + 4050000, NULL);
    pad.touch_x = 650; route_pad(&pad, now + 4060000, NULL);
    pad.touches = 0; route_pad(&pad, now + 4070000, NULL);
    expect_no_input();

    pad.touches = 1; pad.touch_id = 7; pad.touch_x = 500; pad.touch_y = 400;
    route_pad(&pad, now + 5000000, NULL);
    pad.touch_x = 530; pad.touch_y = 360; route_pad(&pad, now + 5010000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_MOVE, 0, 0, 44, -64, 0);
    pad.touches = 0; route_pad(&pad, now + 5020000, NULL);
    expect_no_input();

    /* A two-finger press is WoW's: no click, drag, tap or scroll. */
    pad.touches = 2; pad.touch_id = 8; pad.touch_x = 500; pad.touch_y = 400;
    pad.code = PAD_TOUCHPAD; route_pad(&pad, now + 6000000, NULL);
    pad.touch_y = 300; route_pad(&pad, now + 6010000, NULL);
    pad.code = 0; route_pad(&pad, now + 6020000, NULL);
    pad.touches = 0; route_pad(&pad, now + 6030000, NULL);
    expect_no_input();

    /* A resting finger wobbles without moving the cursor, in any direction
     * and for as long as it rests. */
    pad.touches = 1; pad.touch_id = 11; pad.touch_x = 500; pad.touch_y = 400;
    route_pad(&pad, now + 7100000, NULL);
    for (unsigned i = 0; i < 400; i++)
    {
        static const int wobble[8][2] = {{0,0},{5,0},{4,4},{0,-6},{-5,2},{-7,0},{3,-3},{0,7}};
        pad.touch_x = 500 + wobble[i % 8][0]; pad.touch_y = 400 + wobble[i % 8][1];
        route_pad(&pad, now + 7100000 + i * 2000, NULL);
    }
    expect_no_input();
    /* Slow movement still gets through one or two pixels at a time, and a
     * long slide loses only the slack. */
    int total = 0;
    pad.touch_x = 500; pad.touch_y = 400; route_pad(&pad, now + 7950000, NULL);
    for (unsigned i = 1; i <= 100; i++)
    {
        pad.touch_x = 500 + i; route_pad(&pad, now + 7950000 + i * 100, NULL);
        if (!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0)) continue;
        assert(event.mouse.x > 0 && event.mouse.x <= 2 && !event.mouse.y);
        total += event.mouse.x;
    }
    assert(total == 184);
    pad.touches = 0; route_pad(&pad, now + 7970000, NULL);
    expect_no_input();

    /* A press keeps every move already delivered, even the last few
     * pixels of a flick. Only switch wobble and release roll are held. */
    pad.touches = 1; pad.touch_id = 12; pad.touch_x = 500; pad.touch_y = 400;
    route_pad(&pad, now + 8000000, NULL);
    pad.touch_x = 512; route_pad(&pad, now + 8100000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_MOVE, 0, 0, 8, 0, 0);
    pad.touch_x = 516; route_pad(&pad, now + 8130000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_MOVE, 0, 0, 8, 0, 0);
    pad.touch_x = 514; pad.touch_y = 408;
    pad.code = PAD_TOUCHPAD; route_pad(&pad, now + 8170000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_LEFT, 1, 0, 0, 0);
    expect_no_input();
    pad.touch_x = 534; pad.touch_y = 420; route_pad(&pad, now + 8200000, NULL);
    expect_no_input();
    pad.touch_x = 520; pad.code = 0; route_pad(&pad, now + 8300000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_LEFT, 0, 0, 0, 0);
    expect_no_input();
    pad.touch_x = 540; route_pad(&pad, now + 8350000, NULL);
    expect_no_input();
    /* The hold is over, but a finger settling again stays inside the slack. */
    pad.touch_x = 545; route_pad(&pad, now + 8300000 + TOUCH_RELEASE_HOLD_US, NULL);
    expect_no_input();
    pad.touch_x = 558; route_pad(&pad, now + 8400000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_MOVE, 0, 0, 10, 0, 0);
    /* Leaving the slop while pressed is a drag that starts there, not a jump. */
    pad.code = PAD_TOUCHPAD; route_pad(&pad, now + 9000000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_LEFT, 1, 0, 0, 0);
    pad.touch_x = 577; route_pad(&pad, now + 9050000, NULL);
    expect_no_input();
    pad.touch_x = 590; route_pad(&pad, now + 9060000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_MOVE, 0, 0, 24, 0, 0);
    pad.touch_x = 610; route_pad(&pad, now + 9070000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_MOVE, 0, 0, 40, 0, 0);
    /* Moving on right after the release only loses the slack. */
    pad.code = 0; route_pad(&pad, now + 9080000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_LEFT, 0, 0, 0, 0);
    pad.touch_x = 650; route_pad(&pad, now + 9090000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_MOVE, 0, 0, 40, 0, 0);
    /* A fast flick into a press is kept, not undone. */
    pad.touch_x = 710; route_pad(&pad, now + 9500000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_MOVE, 0, 0, 120, 0, 0);
    pad.code = PAD_TOUCHPAD; route_pad(&pad, now + 9510000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_LEFT, 1, 0, 0, 0);
    pad.code = 0; pad.touches = 0; route_pad(&pad, now + 9520000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_LEFT, 0, 0, 0, 0);
    expect_no_input();

    /* Rapid clicks with a little travel between them. The second press
     * must not undo the movement or send an absolute cursor position. */
    pad.touches = 1; pad.touch_x = 800; route_pad(&pad, now + 9600000, NULL);
    for (unsigned i = 0; i < 4; i++)
    {
        uint64_t at = now + 9610000 + i * 45000;
        pad.touch_x += 40; route_pad(&pad, at, NULL);
        expect_mouse(PS5_DESKTOP_MOUSE_MOVE, 0, 0, i ? 40 : 64, 0, 0);
        pad.code = PAD_TOUCHPAD; pad.touch_y += 4; route_pad(&pad, at + 5000, NULL);
        expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_LEFT, 1, 0, 0, 0);
        pad.code = 0; pad.touch_y -= 4; route_pad(&pad, at + 30000, NULL);
        expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_LEFT, 0, 0, 0, 0);
        expect_no_input();
    }
    pad.touches = 0; route_pad(&pad, now + 9800000, NULL);
    /* Switch closes before the next finger sample. A brief dropout and
     * a replacement contact must not turn a double-click into a drag. */
    for (unsigned i = 0; i < 2; i++)
    {
        uint64_t at = now + 9810000 + i * 50000;
        pad.code = PAD_TOUCHPAD; route_pad(&pad, at, NULL);
        expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_LEFT, 1, 0, 0, 0);
        pad.touches = 1; pad.touch_x = 100; route_pad(&pad, at + 5000, NULL);
        pad.touch_x += 8; route_pad(&pad, at + 10000, NULL);
        pad.touches = 0; route_pad(&pad, at + 15000, NULL);
        pad.touches = 1; pad.touch_id++; pad.touch_x = 1400; route_pad(&pad, at + 20000, NULL);
        pad.touch_x -= 8; route_pad(&pad, at + 25000, NULL);
        pad.touches = 0; pad.code = 0; route_pad(&pad, at + 30000, NULL);
        expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_LEFT, 0, 0, 0, 0);
        expect_no_input();
    }

    /* A disconnect ends the touch without a click. */
    pad.touches = 2; pad.touch_id = 9; route_pad(&pad, now + 7000000, NULL);
    pad.connected = 0; route_pad(&pad, now + 7010000, NULL);
    pad.connected = 1; pad.touches = 0; route_pad(&pad, now + 7020000, NULL);
    expect_no_input();
    assert(voice_setting_reads == reads);
    voice_test_setting = NULL;
}

static struct pointer_event wheel_event;
static unsigned wheel_events;
static void record_wheel(const struct pointer_event *event, void *context)
{
    (void)context;
    assert(event->kind == POINTER_WHEEL);
    wheel_event = *event;
    wheel_events++;
}

static unsigned tap_down, tap_up, tap_left, tap_moves, tap_wheels;
static int tap_cancels, tap_sum;
static void record_tap(const struct pointer_event *event, void *context)
{
    (void)context;
    if (event->kind == POINTER_MOVE) tap_moves++;
    else if (event->kind == POINTER_WHEEL) { tap_wheels++; tap_sum += event->dy; }
    else if (event->kind != POINTER_BUTTON) assert(!"unexpected event");
    else if (event->code != MOUSE_RIGHT) tap_left++;
    else if (!event->down) { assert(tap_up < tap_down); tap_up++; }
    else
    {
        tap_down++;
        if (tap_cancels) pointer_cancel();
    }
}

static uint64_t tap_time;
static int tap_timed;
/* As main.c: the pad's records first, then the frame. */
static void tap_pad(struct input_event *pad, unsigned touches, int x, int y, unsigned ms)
{
    if (tap_timed) tap_time += ms * 1000;
    else for (; ms; ms--) pointer_frame(tap_time += 1000, record_tap, NULL);
    pad->pad_timestamp = tap_timed ? tap_time : 0;
    pad->touches = touches; pad->touch_x = x; pad->touch_y = y;
    pointer_input(pad, record_tap, NULL);
    if (tap_timed) pointer_frame(900000000 + tap_time, record_tap, NULL); /* another clock */
}

static int tap_swipe(struct input_event *pad, const int *steps, unsigned count)
{
    tap_sum = 0;
    tap_pad(pad, 2, 500, 400, 500);
    for (unsigned i = 0; i < count; i++) tap_pad(pad, 2, 500, 400 + steps[i], 10);
    tap_pad(pad, 0, 0, 0, 10);
    return tap_sum;
}

/* A two-finger tap over Battle.net, with WoW's rule. */
static void test_desktop_tap(int timed)
{
    const struct input_event rest = {.kind = INPUT_PAD, .connected = 1, .touch_id = 1,
        .lx = 128, .ly = 128, .rx = 128, .ry = 128};
    struct input_event usb = {.kind = INPUT_MOUSE_BUTTON, .code = MOUSE_RIGHT, .down = 1};
    struct input_event pad = rest;
#define TAPS(n) (tap_down == (n) && tap_up == (n))
    tap_down = tap_up = tap_left = tap_moves = tap_wheels = 0;
    tap_timed = timed;
    pointer_init(PS5_DESKTOP_WIDTH, PS5_DESKTOP_HEIGHT);
    tap_time = 5000000;
    tap_pad(&pad, 0, 0, 0, 1);
    /* Together, with a little wobble: one click, no motion, no scrolling. */
    tap_pad(&pad, 2, 500, 400, 16); tap_pad(&pad, 2, 520, 420, 50); tap_pad(&pad, 0, 0, 0, 50);
    assert(TAPS(1) && !tap_moves && !tap_wheels);
    /* A second finger beside one that rests; lifted one by one without a nudge. */
    tap_pad(&pad, 1, 500, 400, 500); tap_pad(&pad, 2, 500, 400, 400); tap_pad(&pad, 1, 500, 400, 100);
    assert(TAPS(2));
    tap_pad(&pad, 1, 510, 405, 79);
    assert(!tap_moves);
    tap_pad(&pad, 1, 520, 410, 1);
    assert(tap_moves == 1);
    tap_pad(&pad, 0, 0, 0, 20);
    /* The first finger lifts first: the other one takes its place. */
    tap_pad(&pad, 2, 500, 400, 500); pad.touch_id = 2; tap_pad(&pad, 1, 900, 700, 60); tap_pad(&pad, 0, 0, 0, 20);
    assert(TAPS(3) && tap_moves == 1);
    /* A new finger right after a tap moves the pointer at once. */
    tap_pad(&pad, 2, 500, 400, 500); tap_pad(&pad, 0, 0, 0, 50);
    tap_pad(&pad, 1, 500, 400, 10); tap_pad(&pad, 1, 510, 400, 10); tap_pad(&pad, 0, 0, 0, 10);
    assert(TAPS(4) && tap_moves == 2);
    /* 250 ms and 40 units are still a tap; more is not, nor is one finger. */
    tap_pad(&pad, 2, 500, 400, 500); tap_pad(&pad, 2, 500, 440, 50); tap_pad(&pad, 0, 0, 0, 200);
    assert(TAPS(5));
    tap_pad(&pad, 2, 500, 400, 500); tap_pad(&pad, 0, 0, 0, 251);
    tap_pad(&pad, 1, 500, 400, 500); tap_pad(&pad, 0, 0, 0, 50);
    assert(TAPS(5) && !tap_wheels);
    tap_pad(&pad, 2, 500, 400, 500); tap_pad(&pad, 2, 500, 441, 20); tap_pad(&pad, 0, 0, 0, 20);
    assert(TAPS(5) && tap_wheels == 1);
    /* Slow fingers scroll once the time for a tap is over. */
    tap_pad(&pad, 2, 500, 400, 500); tap_pad(&pad, 2, 500, 403, 100);
    assert(tap_wheels == 1);
    tap_pad(&pad, 2, 500, 406, 200);
    assert(tap_wheels == 2);
    tap_pad(&pad, 0, 0, 0, 20);
    /* The same swipe scrolls the same, in however many records it comes. */
    assert(tap_swipe(&pad, (int[]){60}, 1) == 120);
    assert(tap_swipe(&pad, (int[]){10, 40, 41, 60}, 4) == 120);
    assert(tap_swipe(&pad, (int[]){39, 60}, 2) == 120);
    assert(TAPS(5) && !tap_left);
    /* A press with two fingers stays one right click, a press with one left. */
    tap_pad(&pad, 2, 500, 400, 500); pad.code = PAD_TOUCHPAD; tap_pad(&pad, 2, 500, 400, 30);
    assert(tap_down == 6 && tap_up == 5);
    pad.code = 0; tap_pad(&pad, 2, 500, 400, 50); tap_pad(&pad, 0, 0, 0, 20);
    assert(TAPS(6) && !tap_left);
    tap_pad(&pad, 1, 500, 400, 500); pad.code = PAD_TOUCHPAD; tap_pad(&pad, 1, 500, 400, 30);
    pad.code = 0; tap_pad(&pad, 1, 500, 400, 50); tap_pad(&pad, 0, 0, 0, 20);
    assert(TAPS(6) && tap_left == 2);
    /* A press that comes as one finger lifts is that press alone. */
    tap_pad(&pad, 2, 500, 400, 500); pad.code = PAD_TOUCHPAD; tap_pad(&pad, 1, 500, 400, 30);
    pad.code = 0; tap_pad(&pad, 1, 500, 400, 50); tap_pad(&pad, 0, 0, 0, 20);
    assert(TAPS(6) && tap_left == 4);
    /* With Circle or a USB mouse's right button held it is down already. */
    pad.code = PAD_CIRCLE; tap_pad(&pad, 0, 0, 0, 500);
    tap_pad(&pad, 2, 500, 400, 20); tap_pad(&pad, 0, 0, 0, 50);
    assert(tap_down == 7 && tap_up == 6);
    pad.code = 0; tap_pad(&pad, 0, 0, 0, 20);
    assert(TAPS(7));
    pointer_input(&usb, record_tap, NULL);
    tap_pad(&pad, 2, 500, 400, 500); tap_pad(&pad, 0, 0, 0, 50);
    assert(tap_down == 8 && tap_up == 7);
    usb.down = 0; pointer_input(&usb, record_tap, NULL);
    assert(TAPS(8));
    /* Lost to a disconnect or the PS5's own menu, or cancelled: no click. */
    tap_pad(&pad, 2, 500, 400, 500); pad.connected = 0; tap_pad(&pad, 0, 0, 0, 50); pad = rest;
    tap_pad(&pad, 0, 0, 0, 50);
    tap_pad(&pad, 2, 500, 400, 500); pad.intercepted = 1; tap_pad(&pad, 0, 0, 0, 50); pad = rest;
    tap_pad(&pad, 0, 0, 0, 50);
    tap_pad(&pad, 2, 500, 400, 500); pointer_cancel(); tap_pad(&pad, 0, 0, 0, 50);
    assert(TAPS(8));
    /* The click closed the menu: Battle.net gets no release, and the finger
     * still down does not move its pointer. */
    tap_cancels = 1;
    tap_moves = 0;
    tap_pad(&pad, 2, 500, 400, 500); tap_pad(&pad, 1, 500, 400, 50);
    tap_pad(&pad, 1, 520, 400, 10); tap_pad(&pad, 1, 540, 400, 10);
    assert(tap_down == 9 && tap_up == 8 && !tap_moves);
    tap_pad(&pad, 0, 0, 0, 10);
    tap_cancels = 0;
    tap_pad(&pad, 2, 500, 400, 500); tap_pad(&pad, 0, 0, 0, 50);
    assert(tap_down == 10 && tap_up == 9);
    /* The same with both fingers lifted: a new finger moves at once. */
    tap_cancels = 1;
    tap_pad(&pad, 2, 500, 400, 500); tap_pad(&pad, 0, 0, 0, 50);
    tap_pad(&pad, 1, 500, 400, 10); tap_pad(&pad, 1, 520, 400, 10);
    assert(tap_down == 11 && tap_up == 9 && tap_moves == 1);
    tap_cancels = 0;
    /* Fingers that were down already at a cancel are no tap; new ones are. */
    tap_pad(&pad, 2, 500, 400, 500); pointer_cancel();
    tap_pad(&pad, 2, 500, 400, 20); tap_pad(&pad, 0, 0, 0, 30);
    assert(tap_down == 11);
    tap_pad(&pad, 2, 500, 400, 30); tap_pad(&pad, 0, 0, 0, 50);
    assert(tap_down == 12 && tap_up == 10);
    if (timed)
    {
        /* A record without its time ends the chance of a tap: never a scroll
         * and a click of the same fingers. */
        tap_wheels = 0;
        tap_pad(&pad, 2, 500, 400, 500);
        pad.touch_y = 410; pad.pad_timestamp = 0; pointer_input(&pad, record_tap, NULL);
        assert(tap_wheels == 1);
        tap_pad(&pad, 0, 0, 0, 50);
        assert(tap_down == 12);
        /* Late frames: both records in one poll keep their own times, also
         * right after a cancel, before any frame. */
        for (int i = 0; i < 2; i++)
        {
            pointer_cancel();
            pad.touches = 0; pad.pad_timestamp = tap_time += 500000;
            pointer_input(&pad, record_tap, NULL);
            pad.touches = 2; pad.touch_x = 500; pad.touch_y = 400; pad.pad_timestamp = tap_time += 500000;
            pointer_input(&pad, record_tap, NULL);
            if (i) pointer_frame(900000000 + tap_time + 1, record_tap, NULL);
            pad.touches = 0; pad.pad_timestamp = tap_time += i ? 400000 : 100000;
            pointer_input(&pad, record_tap, NULL);
        }
        assert(tap_down == 13 && tap_up == 11);
    }
#undef TAPS
    pointer_cancel();
}

static void test_mouse_scroll(void)
{
    struct input_event wheel = {.kind = INPUT_MOUSE_WHEEL, .dx = 2, .dy = -3};
    pointer_init(PS5_DESKTOP_WIDTH, PS5_DESKTOP_HEIGHT);
    pointer_input(&wheel, record_wheel, NULL);
    assert(wheel_event.dx == 240 && wheel_event.dy == 360); /* default is unchanged */
    for (int enabled = 0; enabled <= 1; enabled++)
    {
        pointer_set_invert_scroll(enabled);
        pointer_cancel(); /* input focus changes must preserve the preference */
        unsigned before = wheel_events;
        pointer_input(&wheel, record_wheel, NULL);
        assert(wheel_events == before + 1);
        assert(wheel_event.dx == (enabled ? -240 : 240));
        assert(wheel_event.dy == (enabled ? -360 : 360));
        wheel.dx = -wheel.dx; wheel.dy = -wheel.dy;
        pointer_input(&wheel, record_wheel, NULL);
        assert(wheel_event.dx == (enabled ? 240 : -240));
        assert(wheel_event.dy == (enabled ? 360 : -360));
        wheel.dx = -wheel.dx; wheel.dy = -wheel.dy;

        struct input_event pad = {.kind = INPUT_PAD, .connected = 1,
            .lx = 128, .ly = 128, .rx = 128, .ry = 128,
            .touches = 2, .touch_id = 1, .touch_x = 100, .touch_y = 100};
        pointer_input(&pad, record_wheel, NULL);
        pad.touch_x += 7; pad.touch_y -= 9;
        pointer_input(&pad, record_wheel, NULL);
        assert(wheel_event.dx == -14 && wheel_event.dy == -18);
        pointer_cancel();
        pad.touches = 0; pad.rx = 0; pad.ry = 0;
        pointer_input(&pad, record_wheel, NULL);
        pointer_frame(1000000, record_wheel, NULL);
        pointer_frame(1100000, record_wheel, NULL);
        assert(wheel_event.dx == -96 && wheel_event.dy == 96);
    }
    pointer_set_invert_scroll(0);
    pointer_cancel();
}

static void test_mouse_scroll_startup(void)
{
    static const struct { const char *text; int enabled, touchpad; } cases[] = {
        {NULL, 1, 1}, {"speed=2\n", 1, 1}, {"invert_scroll=off\n", 0, 1},
        {"speed=2\tinvert_scroll=on\nother=keep\n", 1, 1},
        {"speed=2\tinvert_scroll=off\nother=keep\n", 0, 1},
        {"invert_scroll=invalid\n", 1, 1}, {"invert_scroll=OFF\n", 1, 1},
        {"invert_scroll=on invert_scroll=off\n", 1, 1},
        {"other_invert_scroll=off\n", 1, 1}, {"invert_scroll=off-extra\n", 1, 1},
        {"touchpad_mouse=off\n", 1, 0}, {"invert_scroll=off\ntouchpad_mouse=off\n", 0, 0},
        {"touchpad_mouse=on invert_scroll=off\n", 0, 1}, {"touchpad_mouse=OFF\n", 1, 1},
        {"touchpad_mouse=off touchpad_mouse=off\n", 1, 1}, {"my_touchpad_mouse=off\n", 1, 1},
    };
    struct input_event wheel = {.kind = INPUT_MOUSE_WHEEL, .dx = 1, .dy = 1};
    union ps5_title_input event;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        mouse_test_setting = cases[i].text;
        pointer_set_invert_scroll(!cases[i].enabled);
        unsigned reads_before = mouse_setting_reads;
        unsigned starts_before = input_start_calls;
        int before = mode_calls;
        assert(pw_title_input_start() == EAGAIN);
        assert(mode_calls == before + 1);
        assert(mouse_setting_reads == reads_before + 1 && input_start_calls == starts_before + 1);
        assert(pw_dualsense_enabled());
        assert(touchpad_mouse == cases[i].touchpad);
        assert(!strcmp(logged_line, cases[i].touchpad ? "title touchpad mouse=on" : "title touchpad mouse=off"));
        mouse_test_setting = "invert_scroll=invalid\n"; /* no per-event reread */
        on_input(&wheel, NULL);
        assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        assert(event.header.type == PS5_DESKTOP_MOUSE);
        assert(event.mouse.kind == (PS5_DESKTOP_MOUSE_WHEEL | PS5_TITLE_MOUSE_RELATIVE));
        assert(event.mouse.wheel_x == (cases[i].enabled ? -120 : 120));
        assert(event.mouse.wheel_y == (cases[i].enabled ? 120 : -120));
        assert(mouse_setting_reads == reads_before + 1);
        assert(!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    }
    /* XInput, saved by an older version, is ignored; the rest of the file isn't. */
    mouse_test_setting = "dualsense=off touchpad_mouse=off\n";
    assert(pw_title_input_start() == EAGAIN && pw_dualsense_enabled() && !touchpad_mouse);
    mouse_test_setting = "dualsense=off\n";
    assert(pw_title_input_start() == EAGAIN && pw_dualsense_enabled() && touchpad_mouse);
    mouse_test_setting = NULL;
    pointer_set_invert_scroll(0);
    pointer_cancel();
}

/* What WoW reads: d-pad and face buttons, shoulders and sticks, touchpad. */
enum { WOW_CROSS = 0x20, WOW_L3 = 0x4000, WOW_R3 = 0x8000, WOW_TOUCHPAD = 0x20000 };
static unsigned pad_buttons(void)
{
    uint8_t input[64];
    assert(!pw_pad_exchange(input, NULL));
    return (input[8] ^ 8) | input[9] << 8 | input[10] << 16;
}

/* Menu "Touchpad mouse in WoW" off: the touchpad never moves or clicks the
 * mouse; WoW gets its presses and both contacts. */
static void test_touchpad_mouse_off(void)
{
    struct input_event pad = {.kind = INPUT_PAD, .connected = 1,
        .lx = 128, .ly = 128, .rx = 128, .ry = 128};
    union ps5_title_input event;
    uint8_t input[64];
    uint64_t now = input_now_us() + 800000000;
    while (pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0)) {}
    pointer_init(PS5_DESKTOP_WIDTH, PS5_DESKTOP_HEIGHT);
    voice_hold = (struct voice_hold){0};
    voice_pending = (struct voice_pending){0};
    chord_previous = chord_pending = chord_swallowed = chord_taps = 0;
    touch_session = (struct touch_session){0};
    voice_test_setting = "voice=off";
    touchpad_mouse = 0;
    pad.touches = 1; pad.touch_id = 4; pad.touch_x = pad.touch_y = 300;
    route_pad(&pad, now, NULL);
    pad.touch_x += 40; pad.touch_y -= 20;
    route_pad(&pad, now + 1000, NULL);
    assert(!pad_buttons());
    for (unsigned fingers = 1; fingers <= 2; fingers++)
    {
        pad.touches = fingers; pad.touch2_id = 5;
        pad.code = PAD_TOUCHPAD;
        route_pad(&pad, now + 2000, NULL);
        assert(pad_buttons() == WOW_TOUCHPAD);
        assert(!pw_pad_exchange(input, NULL) && input[33] == 4 && input[37] == (fingers == 2 ? 5 : 128));
        pad.touch_x += 30;
        route_pad(&pad, now + 3000, NULL);
        pad.code = 0; pad.touches = 0;
        route_pad(&pad, now + 4000, NULL);
        assert(!pad_buttons());
        now += 10000;
    }
    /* A disconnect mid-press releases it. */
    pad.touches = 1; pad.code = PAD_TOUCHPAD;
    route_pad(&pad, now, NULL);
    assert(pad_buttons() == WOW_TOUCHPAD);
    pad.connected = 0; pad.code = 0; pad.touches = 0;
    route_pad(&pad, now + 1000, NULL);
    assert(!pad_buttons());
    pad.connected = 1;
    route_pad(&pad, now + 2000, NULL);
    expect_no_input(); /* no motion, click or key in all of this */
    /* On (the default): a press is a left click, and not WoW's. */
    touchpad_mouse = 1;
    pad.touches = 1; pad.touch_x = pad.touch_y = 300; pad.code = PAD_TOUCHPAD;
    route_pad(&pad, now + 4000, NULL);
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0) && event.mouse.down);
    assert(!pad_buttons());
    pad.code = 0; pad.touches = 0;
    route_pad(&pad, now + 5000, NULL);
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0) && !event.mouse.down);
    voice_test_setting = NULL;
}

static int read_at(union ps5_title_input *event, int x, int y)
{
    return pw_title_read_input(event, sizeof(*event), x, y, PS5_DESKTOP_WIDTH, PS5_DESKTOP_HEIGHT);
}

/* Moves we did not send are logged with the last press; nothing is undone. */
static void test_cursor_jump(void)
{
    union ps5_title_input event;
    struct input_event pad = {.kind = INPUT_PAD, .connected = 1, .code = PAD_TOUCHPAD, .touches = 1,
        .touch_id = 50, .touch_x = 500, .touch_y = 400, .lx = 128, .ly = 128, .rx = 128, .ry = 128};
    while (read_at(&event, 300, 200)) {}
    route_pad(&pad, input_now_us(), NULL);
    assert(read_at(&event, 300, 200) && event.mouse.down);
    logged_line[0] = 0;
    assert(!read_at(&event, 330, 210) && !logged_line[0]);  /* small */
    assert(!read_at(&event, 960, 540));
    assert(strstr(logged_line, "title cursor jumped from=330,210 to=960,540 pressed=0x100000 two_finger=0 since_ms="));
    logged_line[0] = 0;
    assert(!read_at(&event, 960, 540) && !logged_line[0]);  /* once */
    relative_motion(100, 0);
    assert(read_at(&event, 960, 540) && !read_at(&event, 1160, 540) && !logged_line[0]); /* ours */
    assert(!read_at(&event, 960, 540) && logged_line[0]);
    pad.code = 0; pad.touches = 0; route_pad(&pad, input_now_us(), NULL);
    assert(read_at(&event, 960, 540) && !event.mouse.down);
    assert(!read_at(&event, 960, 540));
}

/* A text box selected on purpose opens the keyboard, once per press.
 * WoW reports the box at `at`; the launcher looks `later` us after that. */
static void text_box(int active, uint64_t at, uint64_t later)
{
    pw_title_text_input(active, 1);
    if (active) text_focus_at = at;
    text_focus_tick(at + later);
}

static void test_text_focus(void)
{
    struct input_event pad = {.kind = INPUT_PAD, .connected = 1, .code = PAD_TOUCHPAD,
        .lx = 128, .ly = 128, .rx = 128, .ry = 128};
    uint64_t now = input_now_us() + 1700000000;
    int calls = osk_calls, saved_user = user;
    user = 1; osk_open = 0; keyboard_typed = 0;
    route_pad(&pad, now, NULL);
    pad.code = 0; route_pad(&pad, now + 100000, NULL);
    text_box(1, now + 150000, 200000);                      /* start-up default, never off yet */
    assert(osk_calls == calls && !osk_open);
    text_box(0, now + 200000, 0);
    text_box(1, now + 2000000, 200000);                     /* nobody pressed anything */
    assert(osk_calls == calls && !osk_open);
    text_box(0, now + 2300000, 0);
    now += 3000000;
    pad.code = PAD_TOUCHPAD; route_pad(&pad, now, NULL);
    pw_title_text_input(1, 2); text_focus_tick(now);        /* other signals are only logged */
    /* On for an instant, as at login. */
    text_box(1, now + 10000, 0);
    assert(osk_calls == calls && !osk_open);
    text_box(0, now + 20000, 200000);
    assert(osk_calls == calls);
    /* A click selects the box as it goes down; the release comes after. */
    text_box(1, now + 30000, 50000);
    assert(osk_calls == calls && !osk_open);
    pad.code = 0; route_pad(&pad, now + 100000, NULL);
    text_focus_tick(now + 30000 + TEXT_FOCUS_SETTLE_US);
    assert(osk_calls == calls + 1 && osk_open);
    osk_open = 0;                                           /* the player closes it */
    pw_title_text_input(1, 1); text_focus_tick(now + 190000); /* still the same box */
    assert(osk_calls == calls + 1);
    pw_title_text_input(0, 1);                              /* WoW selects it again by itself */
    text_box(1, now + 195000, 200000);
    assert(osk_calls == calls + 1 && !osk_open);
    pw_title_text_input(0, 1);                              /* another click, another box */
    pad.code = PAD_TOUCHPAD; route_pad(&pad, now + 196000, NULL);
    pad.code = 0; route_pad(&pad, now + 197000, NULL);
    text_box(1, now + 200000, 200000);
    assert(osk_calls == calls + 2 && osk_open);
    text_box(0, now + 500000, 0);                           /* the box went away */
    assert(osk_calls == calls + 3 && !osk_open);
    /* One opened with L3 + R3 is not ours to close. */
    osk_open = 1; text_box(1, now + 510000, 200000); text_box(0, now + 720000, 0);
    assert(osk_calls == calls + 3 && osk_open);
    osk_open = 0;
    /* Neither voice chat nor somebody typing on a real keyboard wants it. */
    pad.code = PAD_TOUCHPAD; route_pad(&pad, now + 725000, NULL);
    pad.code = 0; route_pad(&pad, now + 726000, NULL);
    voice_chat_open = 1; text_box(1, now + 730000, 200000);
    voice_chat_open = 0; text_box(0, now + 740000, 0);
    pad.code = PAD_TOUCHPAD; route_pad(&pad, now + 745000, NULL);
    pad.code = 0; route_pad(&pad, now + 746000, NULL);
    keyboard_typed = 1; text_box(1, now + 750000, 200000);
    keyboard_typed = 0; text_box(0, now + 760000, 0);
    assert(osk_calls == calls + 3 && !osk_open);
    /* It still works afterwards, on the side away from the cursor. */
    union ps5_title_input event;
    for (int left = 0; left < 2; left++)
    {
        while (read_at(&event, left ? 1700 : 200, 700)) {}
        pad.code = PAD_TOUCHPAD; route_pad(&pad, now + 768000 + left * 1000, NULL);
        pad.code = 0; route_pad(&pad, now + 768500 + left * 1000, NULL);
        text_box(1, now + 770000 + left * 1000, 200000);
        assert(osk_open && osk_left == left);
        text_box(0, now + 990000, 0);
        assert(!osk_open);
    }
    /* WoW's chat buttons open it once, on the right wherever the cursor is.
     * Tabs, the channel list, the tab settings and leaving them select the
     * chat box again: that is not the player's doing. */
    for (unsigned together = 0; together < 2; together++)
    {
        static const unsigned later[] = {PAD_L1, PAD_R1, PAD_SQUARE, PAD_TRIANGLE, PAD_CROSS, PAD_CIRCLE, PAD_DOWN};
        now += 10000000;
        calls = osk_calls;
        while (read_at(&event, 1700, 700)) {}
        if (!together)
        {
            pad.code = PAD_L1; route_pad(&pad, now - 20000, NULL);
            pad.code |= PAD_R1; route_pad(&pad, now - 10000, NULL);
        }
        pad.code = PAD_L1 | PAD_R1 | PAD_DOWN; route_pad(&pad, now, NULL);
        text_box(1, now + 10000, 200000);
        assert(osk_calls == calls + 1 && osk_open && !osk_left);
        pad.code = 0; route_pad(&pad, now + 300000, NULL);
        osk_open = 0;
        for (unsigned i = 0; i < sizeof(later) / sizeof(*later); i++)
        {
            uint64_t at = now + (i + 1) * 500000;
            pad.code = later[i]; route_pad(&pad, at, NULL);
            pw_title_text_input(0, 1);
            pad.code = 0; route_pad(&pad, at + 80000, NULL);
            text_box(1, at + 100000, 200000);
            assert(osk_calls == calls + 1 && !osk_open);
        }
        /* L3 + R3 still opens it, on the side it had for this box. */
        assert(!keyboard_open() && osk_open && !osk_left);
        /* It is the player's now: it stays when the box goes away. */
        text_box(0, now + 5000000, 0);
        assert(osk_open);
        osk_open = 0;
    }
    /* Focus UI selects the bags' search box: on the left, also with the cursor
     * at the middle or on the left. */
    for (unsigned i = 0; i < 2; i++)
    {
        now += 10000000;
        while (read_at(&event, i ? 200 : 959, 434)) {}
        pad.touches = 2; pad.code = PAD_TOUCHPAD; route_pad(&pad, now, NULL);
        pad.touches = 0; pad.code = 0; route_pad(&pad, now + 80000, NULL);
        /* A USB mouse button in between cancels it. */
        if (i)
        {
            struct input_event usb = {.kind = INPUT_MOUSE_BUTTON, .code = 0, .down = 0};
            on_input(&usb, NULL);
            text_box(1, now + 100000, 200000);
            assert(!osk_open);
            pw_title_text_input(0, 1);
            now += 1000000;
            pad.touches = 2; pad.code = PAD_TOUCHPAD; route_pad(&pad, now, NULL);
            pad.touches = 0; pad.code = 0; route_pad(&pad, now + 80000, NULL);
        }
        text_box(1, now + 100000, 200000);
        assert(osk_open && osk_left);
        text_box(0, now + 400000, 0);
        assert(!osk_open);
        assert(!keyboard_open() && osk_left == 0);          /* no box: away from the cursor */
        osk_open = 0;
    }
    /* Presses while the keyboard is open don't reach WoW: they select nothing. */
    now += 10000000;
    calls = osk_calls;
    osk_open = 1;
    pad.code = PAD_L1 | PAD_R1 | PAD_DOWN; route_pad(&pad, now, NULL);
    osk_open = 0;
    route_pad(&pad, now + 5000, NULL);
    pad.code = 0; route_pad(&pad, now + 10000, NULL);
    text_box(1, now + 20000, 200000);
    assert(osk_calls == calls && !osk_open);
    pw_title_text_input(0, 1);
    /* Letting go of a long press selects nothing either. */
    now += 10000000;
    pad.code = PAD_TOUCHPAD; route_pad(&pad, now, NULL);
    pad.code = 0; route_pad(&pad, now + 5000000, NULL);
    text_box(1, now + 5100000, 200000);
    assert(osk_calls == calls && !osk_open);
    pw_title_text_input(0, 1);
    /* A selection from before the press is not that press's. */
    now += 10000000;
    calls = osk_calls;
    pad.code = PAD_TOUCHPAD; route_pad(&pad, now, NULL);
    text_box(1, now - 1000, 200000);
    assert(osk_calls == calls && !osk_open);
    pad.code = 0; route_pad(&pad, now + 300000, NULL);
    text_box(0, now + 310000, 0);
    /* The Circle that closes it stays from WoW until it is released. */
    osk_open = 1; route_pad(&pad, now + 1000000, NULL);
    osk_open = 0;
    pad.code = PAD_CIRCLE; route_pad(&pad, now + 1200000, NULL);
    route_pad(&pad, now + 2000000, NULL);
    assert(!pad_buttons());
    pad.code = 0; route_pad(&pad, now + 2010000, NULL);
    pad.code = PAD_CIRCLE; route_pad(&pad, now + 2100000, NULL);
    assert(pad_buttons());
    pad.code = PAD_R1; route_pad(&pad, now + 2200000, NULL);
    assert(pad_buttons());
    pad.code = 0; route_pad(&pad, now + 2300000, NULL);
    text_box(0, now + 2300000, 0);
    /* Taking back a long message is one edit, without Enter. */
    while (pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0)) {}
    struct ime_edit cancel = {.erase = 255, .cancel = 1};
    route_ime(&cancel);
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    struct ps5_desktop_voice_edit *back = (void *)&event;
    assert(back->header.type == PS5_DESKTOP_VOICE_EDIT && ps5_desktop_voice_edit_valid(back, back->header.size));
    assert(back->erase == 255 && !back->flags && !back->length);
    expect_no_input();
    cancel.erase = 0; route_ime(&cancel);
    expect_no_input();
    osk_calls = calls; user = saved_user;
}

/* With the touchpad mouse on: a two-finger press is WoW's. */
static void test_game_press(void)
{
    struct input_event pad = {.kind = INPUT_PAD, .connected = 1, .lx = 128, .ly = 128, .rx = 128, .ry = 128,
        .touches = 2, .touch_id = 40, .touch_x = 500, .touch_y = 400, .touch2_id = 41, .touch2_x = 900, .touch2_y = 400};
    uint8_t input[64];
    uint64_t now = input_now_us() + 1800000000;
    assert(touchpad_mouse && !osk_open);
    route_pad(&pad, now, NULL);
    pad.code = PAD_TOUCHPAD; route_pad(&pad, now + 10000, NULL);
    assert(!pw_pad_exchange(input, NULL) && input[10] == 2 && input[33] == 128 && input[37] == 128);
    /* It stays WoW's when a finger lifts or slides, and moves nothing. */
    pad.touches = 1; pad.touch_x = 700; route_pad(&pad, now + 20000, NULL);
    pad.touch_x = 800; route_pad(&pad, now + 30000, NULL);
    assert(!pw_pad_exchange(input, NULL) && input[10] == 2);
    pad.code = 0; route_pad(&pad, now + 40000, NULL);
    assert(!pw_pad_exchange(input, NULL) && !input[10]);
    pad.touches = 0; route_pad(&pad, now + 50000, NULL);
    expect_no_input();
    /* One finger is still a click, also when a second lands during it. */
    pad.touches = 1; pad.touch_id = 42; pad.code = PAD_TOUCHPAD; route_pad(&pad, now + 900000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_LEFT, 1, 0, 0, 0);
    pad.touches = 2; route_pad(&pad, now + 910000, NULL);
    assert(!pw_pad_exchange(input, NULL) && !input[10]);
    pad.touches = 0; pad.code = 0; route_pad(&pad, now + 920000, NULL);
    expect_mouse(PS5_DESKTOP_MOUSE_BUTTON, PS5_DESKTOP_BUTTON_LEFT, 0, 0, 0, 0);
    expect_no_input();
}

static void test_dualsense(void)
{
    struct wine_ps5_gamepad_state state;
    union ps5_title_input message;
    struct input_event sample = {.kind = INPUT_PAD, .connected = 1, .pad_timestamp = 123,
        .code = PAD_RIGHT | PAD_UP | PAD_CROSS | PAD_L2 | PAD_TOUCHPAD | PAD_OPTIONS,
        .lx = 0, .ly = 255, .rx = 127, .ry = 128, .l2 = 50, .r2 = 4,
        .touches = 2, .touch_id = 5, .touch_x = 0x456, .touch_y = 0x321,
        .touch2_id = 6, .touch2_x = 0x123, .touch2_y = 0x333,
        .angular_velocity = {-1.f, 0.f, 100.f}, .acceleration = {0, 1, -1}};
    uint8_t input[64], output[48] = {2, 1, 4, 17, 18, [45] = 9, 8, 7};
    while (pw_title_read_input(&message, sizeof(message), 0, 0, 0, 0)) {}
    mouse_test_setting = "touchpad_mouse=on";
    int before = mode_calls;
    mode_result = -1; /* Unsupported rumble must not disable input. */
    assert(pw_title_input_start() == EAGAIN && pw_dualsense_enabled() && touchpad_mouse);
    assert(mode_calls == before + 1);
    mode_result = 0;
    gamepad_update(&sample, sample.code);
    assert(!pw_pad_exchange(input, NULL) && !input[10] && input[33] == 128 && input[37] == 128);
    osk_open = 0;
    test_game_press();
    usb_sequence = 0;
    mouse_test_setting = "touchpad_mouse=off";
    assert(pw_title_input_start() == EAGAIN && pw_dualsense_enabled() && !touchpad_mouse);
    assert(mode_calls == before + 2);
    osk_open = 0;
    route_pad(&sample, input_now_us(), NULL);
    assert(!pw_title_read_input(&message, sizeof(message), 0, 0, 0, 0));
    assert(pw_title_get_gamepad(0, &state, 1) == 1167);
    assert(pw_title_set_gamepad_vibration(0, 0, 0) == 1167);
    assert(!pw_pad_exchange(input, NULL));
    assert(!memcmp(input, (uint8_t[]){1,0,255,127,128,50,4,1,0x21,0x24,2}, 11));
    assert(input[16] == 0x6c && input[17] == 0xfc && input[20] == 255 && input[21] == 127);
    assert(input[25] == 32 && input[27] == 224 && input[28] == 113 && input[29] == 1);
    assert(!memcmp(input + 33, (uint8_t[]){5,0x56,0x14,0x32,6,0x23,0x31,0x33}, 8));
    voice_pulses = 0; /* Start a fresh session after the voice routing tests. */
    int calls = vibration_calls;
    assert(!pw_pad_exchange(NULL, output) && vibration_calls == calls);
    vibration_tick(0);
    assert(motors[0] == 18 && motors[1] == 17 && !memcmp(light, output + 45, 3));
    /* Improved compatible rumble, then a voice pulse over the game effect. */
    output[1] = 2;
    output[39] = 4;
    output[3] = 0;
    output[4] = 255;
    assert(!pw_pad_exchange(NULL, output));
    vibration_tick(4000);
    assert(motors[0] == 255 && !motors[1]);
    voice_pulse(1, 8000);
    vibration_tick(8000);
    assert(motors[0] == 70 && motors[1] == 70);
    vibration_tick(73000);
    assert(motors[0] == 255 && !motors[1]);
    /* SDL clears all emulation flags to stop. A later voice pulse must
     * not bring back the old game effect. */
    memset(output + 1, 0, sizeof(output) - 1);
    assert(!pw_pad_exchange(NULL, output));
    vibration_tick(77000);
    assert(!motors[0] && !motors[1]);
    voice_pulse(1, 81000);
    vibration_tick(81000);
    vibration_tick(146000);
    assert(!motors[0] && !motors[1]);
    /* A stop during a voice pulse takes effect at its trailing edge. */
    output[1] = 3;
    output[3] = 255;
    assert(!pw_pad_exchange(NULL, output));
    vibration_tick(150000);
    assert(!motors[0] && motors[1] == 255);
    voice_pulse(1, 154000);
    vibration_tick(154000);
    output[1] = 0;
    assert(!pw_pad_exchange(NULL, output));
    vibration_tick(158000);
    assert(motors[0] == 70 && motors[1] == 70);
    vibration_tick(219000);
    assert(!motors[0] && !motors[1]);
    output[1] = 12;
    output[11] = 0x25; output[12] = 0x44; output[14] = 6;
    output[22] = 0x21; output[23] = 2; output[25] = 0x18;
    assert(!pw_pad_exchange(NULL, output) && triggers.mask == 3);
    assert(triggers.side[0].mode == 4 && triggers.side[0].data[1] == 4);
    assert(triggers.side[1].mode == 2 && !memcmp(triggers.side[1].data, (uint8_t[]){2,6,7}, 3));
    output[22] = 0x26; output[31] = 80;
    output[11] = 5;
    assert(!pw_pad_exchange(NULL, output) && triggers.side[0].mode == 6);
    assert(triggers.side[0].data[0] == 80 && triggers.side[0].data[2] == 4 && !triggers.side[1].mode);
    output[0] = 0;
    assert(pw_pad_exchange(NULL, output) && pw_pad_exchange(NULL, NULL));
    osk_open = 1;
    route_pad(&sample, input_now_us(), NULL);
    assert(!pw_pad_exchange(input, NULL) && input[8] == 8 && input[33] == 128 && !input[10]);
    osk_open = 0;
    sample.connected = 0;
    route_pad(&sample, input_now_us(), NULL);
    assert(!pw_pad_exchange(input, NULL) && input[1] == 128 && input[37] == 128 && !input[5]);
}

static uint32_t sensor_clock(void)
{
    uint8_t input[64];
    uint32_t clock;
    assert(!pw_pad_exchange(input, NULL));
    memcpy(&clock, input + 28, sizeof(clock));
    return clock;
}

/* The sensor clock never steps back: SDL would jump 24 minutes ahead. */
static void test_sensor_clock(void)
{
    struct input_event sample = {.kind = INPUT_PAD, .connected = 1,
        .lx = 128, .ly = 128, .rx = 128, .ry = 128};
    uint64_t now = input_now_us() + 3000000000ull;
    sample.pad_timestamp = usb_clock_at + 1000;
    route_pad(&sample, now, NULL);
    uint32_t clock = sensor_clock();
    sample.pad_timestamp += 500;
    route_pad(&sample, now + 4000, NULL);
    assert(sensor_clock() == clock + 1500);
    route_pad(&sample, now + 8000, NULL); /* the same sample again */
    assert(sensor_clock() == clock + 1500);
    osk_open = 1;
    sample.pad_timestamp += 100;
    route_pad(&sample, now + 12000, NULL);
    assert(sensor_clock() == clock + 1800);
    osk_open = 0;
    route_pad(&sample, now + 1000000, NULL);
    struct input_event gone = {.kind = INPUT_PAD, .lx = 128, .ly = 128, .rx = 128, .ry = 128};
    route_pad(&gone, now + 1004000, NULL);
    assert(sensor_clock() == clock + 1800);
    /* It comes back with a clock of its own that starts lower. */
    sample.pad_timestamp = 50;
    route_pad(&sample, now + 1008000, NULL);
    assert(sensor_clock() == clock + 1800);
    sample.pad_timestamp = 150;
    route_pad(&sample, now + 1012000, NULL);
    assert(sensor_clock() == clock + 2100);
    /* The 32-bit counter itself still wraps. */
    sample.pad_timestamp += 0x100000000ull + 10;
    route_pad(&sample, now + 1016000, NULL);
    assert(sensor_clock() == clock + 2130);
}

/* A pad that comes back is set up like at the start. */
static void test_reconnect(void)
{
    struct input_event sample = {.kind = INPUT_PAD, .connected = 1,
        .lx = 128, .ly = 128, .rx = 128, .ry = 128};
    struct input_event gone = sample;
    uint8_t output[48] = {2, 8, 4, [22] = 0x21, 2, [25] = 0x18, [45] = 1, 2, 3};
    uint64_t now = input_now_us() + 4000000000ull;
    gone.connected = 0;
    route_pad(&sample, now, NULL);
    pad_setup_tick(now);
    int modes = mode_calls, motions = motion_calls;
    assert(!pw_pad_exchange(NULL, output));
    pad_setup_tick(now + 4000);
    assert(mode_calls == modes && motion_calls == motions);
    route_pad(&gone, now + 8000, NULL);
    pad_setup_tick(now + 8000);
    assert(mode_calls == modes);
    /* What the game sets meanwhile waits for the pad. */
    int lights = light_calls, effects = trigger_calls;
    output[45] = 9;
    output[1] = 4;
    output[11] = 0x26; output[12] = 4; output[14] = 0; output[20] = 40;
    assert(!pw_pad_exchange(NULL, output));
    assert(light_calls == lights && trigger_calls == effects);
    mode_result = -1; /* refused at first */
    route_pad(&sample, now + 12000, NULL);
    pad_setup_tick(now + 12000);
    assert(mode_calls == modes + 1 && motion_calls == motions + 1);
    assert(light_calls == lights + 1 && light[0] == 9 && light[1] == 2);
    assert(trigger_calls == effects + 1 && triggers.mask == 3 && triggers.side[0].mode == 4 &&
           triggers.side[1].mode == 6);
    pad_setup_tick(now + 16000);
    assert(mode_calls == modes + 1);
    mode_result = 0;
    pad_setup_tick(now + 600000);
    assert(mode_calls == modes + 2);
    pad_setup_tick(now + 1200000);
    assert(mode_calls == modes + 2);
    /* No sample was missed: nothing to do again. */
    route_pad(&sample, now + 1204000, NULL);
    pad_setup_tick(now + 1204000);
    assert(mode_calls == modes + 2);
    /* Always refused: it stops asking. */
    route_pad(&gone, now + 1300000, NULL);
    mode_result = -1;
    route_pad(&sample, now + 1304000, NULL);
    for (unsigned i = 1; i < 20; i++) pad_setup_tick(now + 1300000 + i * 600000);
    assert(mode_calls == modes + 7);
    mode_result = 0;
}

/* The state is sent again when the PS5 may have ignored or refused it. */
static void test_rumble_again(void)
{
    struct input_event sample = {.kind = INPUT_PAD, .connected = 1,
        .lx = 128, .ly = 128, .rx = 128, .ry = 128};
    uint8_t start[48] = {2, 2, [4] = 255, [39] = 4}, stop[48] = {2};
    uint64_t now = input_now_us() + 5000000000ull;
    voice_pulses = 0;
    pad_polled_at = 0;
    route_pad(&sample, now, NULL);
    pad_setup_tick(now);
    now += 10000000;
    rumble_again_until = 0;
    /* In play, each change goes out once. */
    assert(!pw_pad_exchange(NULL, start));
    int calls = vibration_calls;
    vibration_tick(now);
    vibration_tick(now + 200000);
    assert(vibration_calls == calls + 1 && motors[0] == 255);
    assert(!pw_pad_exchange(NULL, stop));
    vibration_tick(now + 400000);
    vibration_tick(now + 600000);
    assert(vibration_calls == calls + 2 && !motors[0]);
    /* Just after the PS5 keyboard: again, until two seconds later. */
    now += 10000000;
    osk_open = 1;
    route_pad(&sample, now - 4000, NULL);
    osk_open = 0;
    route_pad(&sample, now, NULL);
    calls = vibration_calls;
    vibration_tick(now + 1000); /* nothing to send again */
    assert(vibration_calls == calls);
    assert(!pw_pad_exchange(NULL, start));
    vibration_tick(now + 4000);
    motors[0] = 0; /* ignored */
    vibration_tick(now + 50000);
    assert(!motors[0]);
    vibration_tick(now + 104000);
    assert(motors[0] == 255 && vibration_calls == calls + 2);
    /* A stop is never undone by it. */
    assert(!pw_pad_exchange(NULL, stop));
    vibration_tick(now + 108000);
    vibration_tick(now + 300000);
    assert(!motors[0] && vibration_calls == calls + 4);
    calls = vibration_calls;
    vibration_tick(now + 2000001);
    assert(vibration_calls == calls);
    /* The PS5's own menu: once while it is up, however long, then again. */
    sample.intercepted = 1;
    now += 10000000;
    route_pad(&sample, now, NULL);
    assert(!pw_pad_exchange(NULL, start));
    for (unsigned i = 0; i < 100; i++)
    {
        route_pad(&sample, now + i * 100000, NULL);
        vibration_tick(now + i * 100000);
    }
    assert(vibration_calls == calls + 1);
    /* A stop refused behind it is sent when the pad is back. */
    vibration_result = -1;
    assert(!pw_pad_exchange(NULL, stop));
    vibration_tick(now + 10000000);
    assert(vibration_calls == calls + 2 && motors[0] == 255);
    vibration_result = 0;
    sample.intercepted = 0;
    now += 20000000;
    vibration_tick(now);
    assert(vibration_calls == calls + 2);
    route_pad(&sample, now, NULL);
    vibration_tick(now);
    assert(vibration_calls == calls + 3 && !motors[0]);
    /* So is one that was ignored without a word, long ago. */
    now += 10000000;
    assert(!pw_pad_exchange(NULL, start));
    vibration_tick(now);
    sample.intercepted = 1;
    route_pad(&sample, now, NULL);
    assert(!pw_pad_exchange(NULL, stop));
    vibration_tick(now + 4000);
    motors[0] = 255;
    now += 20000000;
    sample.intercepted = 0;
    route_pad(&sample, now, NULL);
    vibration_tick(now);
    assert(!motors[0]);
    /* Taken once more within the two seconds: quiet again. */
    calls = vibration_calls;
    sample.intercepted = 1;
    route_pad(&sample, now + 200000, NULL);
    vibration_tick(now + 200000);
    assert(vibration_calls == calls);
    sample.intercepted = 0;
    route_pad(&sample, now + 300000, NULL);
    vibration_tick(now + 300000);
    assert(vibration_calls == calls + 1);
    /* A refused stop in play is tried again, for two seconds at most. */
    now += 10000000;
    assert(!pw_pad_exchange(NULL, start));
    vibration_tick(now - 100000);
    vibration_result = -1;
    assert(!pw_pad_exchange(NULL, stop));
    calls = vibration_calls;
    for (unsigned i = 0; i < 100; i++) vibration_tick(now + i * 100000);
    assert(vibration_calls == calls + 20);
    vibration_result = 0;
}

/* Nothing keeps running without a pad, or without a game that reads it. */
static void test_rumble_stop(void)
{
    struct input_event sample = {.kind = INPUT_PAD, .connected = 1,
        .lx = 128, .ly = 128, .rx = 128, .ry = 128};
    struct input_event gone = sample;
    uint8_t start[48] = {2, 2 | 8, [4] = 255, [22] = 0x21, 2, [25] = 0x18, [39] = 4}, input[64];
    uint64_t now = input_now_us() + 6000000000ull;
    gone.connected = 0;
    pad_polled_at = 0;
    route_pad(&sample, now, NULL);
    vibration_tick(now);
    now += 10000000;
    assert(!pw_pad_exchange(NULL, start));
    vibration_tick(now);
    assert(motors[0] == 255);
    route_pad(&gone, now + 4000, NULL);
    vibration_tick(now + 4000);
    assert(!motors[0]);
    int calls = vibration_calls;
    /* A stop asked for just before it goes is not lost either. */
    route_pad(&sample, now + 5000, NULL);
    pad_setup_tick(now + 5000);
    assert(!pw_pad_exchange(NULL, start));
    vibration_tick(now + 5000);
    uint8_t stop[48] = {2};
    assert(motors[0] == 255 && !pw_pad_exchange(NULL, stop));
    route_pad(&gone, now + 6000, NULL);
    vibration_tick(now + 6000);
    assert(!motors[0]);
    calls = vibration_calls;
    route_pad(&gone, now + 8000, NULL);
    vibration_tick(now + 8000);
    assert(vibration_calls == calls);
    now += 10000000;
    route_pad(&sample, now, NULL);
    assert(!pw_pad_exchange(NULL, start) && !pw_pad_exchange(input, NULL));
    pad_polled_at = now;
    vibration_tick(now);
    vibration_tick(now + 2000000);
    assert(motors[0] == 255 && triggers.side[0].mode == 4);
    vibration_tick(now + 2004000);
    assert(!motors[0] && triggers.mask & 1 && !triggers.side[0].mode);
    calls = vibration_calls;
    /* A later voice pulse does not bring it back. */
    voice_pulse(1, now + 3000000);
    vibration_tick(now + 3000000);
    vibration_tick(now + 3070000);
    assert(vibration_calls == calls + 2 && !motors[0]);
    /* A stop refused as the pad goes is sent when it is back, much later. */
    now += 10000000;
    route_pad(&sample, now, NULL);
    pad_setup_tick(now);
    pad_polled_at = 0;
    assert(!pw_pad_exchange(NULL, start));
    vibration_tick(now);
    vibration_result = -1;
    route_pad(&gone, now + 4000, NULL);
    vibration_tick(now + 4000);
    assert(motors[0] == 255);
    vibration_result = 0;
    now += 20000000;
    route_pad(&sample, now, NULL);
    pad_setup_tick(now);
    vibration_tick(now);
    assert(!motors[0]);
    /* Triggers the PS5 won't release at first, or of a pad that is away. */
    for (unsigned away = 0; away < 2; away++)
    {
        now += 10000000;
        route_pad(&sample, now, NULL);
        pad_setup_tick(now);
        assert(!pw_pad_exchange(NULL, start) && triggers.side[0].mode == 4);
        pad_polled_at = now;
        if (away) route_pad(&gone, now, NULL);
        else trigger_result = -1;
        vibration_tick(now + 2004000);
        assert(triggers.side[0].mode == 4);
        trigger_result = 0;
        if (!away)
        {
            /* A new effect on the other side does not end the retry. */
            uint8_t right[48] = {2, 4, [11] = 0x21, 2, [14] = 0x18};
            assert(!pw_pad_exchange(NULL, right));
            assert(triggers.mask == 2 && triggers.side[1].mode == 4);
        }
        if (away)
        {
            route_pad(&sample, now + 2600000, NULL);
            pad_setup_tick(now + 2600000);
        }
        else vibration_tick(now + 2600000);
        assert(triggers.mask & 1 && !triggers.side[0].mode);
        assert(away || triggers.side[1].mode == 4);
    }
}

static void test_pad_report(void)
{
    struct input_event sample = {.kind = INPUT_PAD, .connected = 1, .code = PAD_CROSS,
        .lx = 0, .ly = 1, .rx = 2, .ry = 3, .l2 = 9, .pad_timestamp = usb_clock_at + 5};
    uint8_t report[64], next[64];
    gamepad_update(&sample, sample.code);
    assert(!pw_pad_exchange(report, NULL) && !pw_pad_exchange(next, NULL));
    assert(report[8] == (8 | 32) && !report[1]);
    pw_pad_report_release(report);
    /* What a pad at rest sends next, with the same clock. */
    sample = (struct input_event){.kind = INPUT_PAD, .connected = 1, .lx = 128, .ly = 128,
        .rx = 128, .ry = 128, .pad_timestamp = usb_clock_at};
    gamepad_update(&sample, 0);
    usb_sequence--;
    assert(!pw_pad_exchange(next, NULL) && !memcmp(report, next, 64));
}

int main(void)
{
    union ps5_title_input event;
    struct ps5_desktop_key key = {{PS5_DESKTOP_KEY, sizeof(key)}, 4, 1, 0};
    struct input_event device = {.kind = INPUT_MOUSE_MOVE, .dx = -100, .dy = 75};
    struct pointer_event pointer = {.kind = POINTER_MOVE};
    test_mouse_scroll();
    test_desktop_tap(0);
    test_desktop_tap(1);
    test_mouse_scroll_startup();
    {
        const unsigned chord = PAD_L3 | PAD_R3;
        assert(!osk_chord_update(PAD_L3 | PAD_CROSS, 1, 0));
        assert(!osk_chord_update(chord | PAD_CROSS, 1, 100));
        assert(!osk_chord_update(chord, 1, 2000000)); /* no one-second HUD action */
        /* A one-sample drop inside the hold is a flicker, not a release. */
        assert(!osk_chord_update(PAD_R3, 1, 2000001));
        assert(!osk_chord_update(chord, 1, 2000002));
        assert(!osk_chord_update(0, 1, 3000000));
        assert(!osk_chord_update(0, 1, 3039999));
        assert(osk_chord_update(0, 1, 3040000) == 1);
        /* Disconnect cancels rather than opening the keyboard. */
        assert(!osk_chord_update(chord, 1, 4000000));
        assert(!osk_chord_update(chord, 0, 5000000));
        assert(!osk_chord_update(0, 1, 5100000));
    }
    pointer_init(PS5_DESKTOP_WIDTH, PS5_DESKTOP_HEIGHT);
    test_keyboard_logging();
    {
        uint32_t image[CURSOR_SLOT_BYTES / sizeof(uint32_t)];
        cursor_build_image(image);
        for (unsigned y = 0; y < CURSOR_IMAGE_SIDE; y++)
            for (unsigned x = 0; x < CURSOR_IMAGE_SIDE; x++)
            {
                uint32_t expected = 0;
                if (y < PS5_CURSOR_HEIGHT && x < PS5_CURSOR_WIDTH)
                {
                    char pixel = ps5_cursor_arrow[y][x];
                    expected = pixel == '#' ? 0xff000000u :
                               pixel == '.' ? 0xffffffffu : 0;
                }
                assert(image[y * CURSOR_IMAGE_SIDE + x] == expected);
            }
    }
    assert(!pw_title_read_input(&event, sizeof(event), 1920, 1080, 3840, 2160));
    assert(cursor_x == 960 && cursor_y == 540);
    enqueue(&key);
    assert(!pw_title_read_input(&event, sizeof(event) - 1, 0, 0, 0, 0));
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    assert(event.key.usage == 4 && event.key.down == 1);
    for (unsigned i = 0; i <= INPUT_QUEUE_SIZE; i++) enqueue(&key);
    assert(count == 1);
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    assert(event.header.type == PS5_TITLE_INPUT_RESET);
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    assert(event.header.type == PS5_DESKTOP_KEY);
    assert(!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    enqueue(&key);
    pthread_mutex_lock(&input_lock);
    enqueue(&key); /* must return without waiting on our held mutex */
    pthread_mutex_unlock(&input_lock);
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    assert(event.header.type == PS5_TITLE_INPUT_RESET);
    assert(!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    on_input(&device, NULL);
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    assert(event.mouse.kind == (PS5_DESKTOP_MOUSE_MOVE | PS5_TITLE_MOUSE_RELATIVE));
    assert(event.mouse.x == -100 && event.mouse.y == 75);
    on_pointer(&pointer, NULL);
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    assert(event.mouse.kind == PS5_DESKTOP_MOUSE_MOVE);
    device = (struct input_event){.kind = INPUT_KEY, .code = 0x45, .down = 1};
    on_input(&device, NULL);
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    assert(event.key.usage == 0x45 && event.key.down);
    device.down = 0;
    on_input(&device, NULL);
    assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    assert(event.key.usage == 0x45 && !event.key.down);
    user = 1;
    device = (struct input_event){.kind = INPUT_PAD, .connected = 1, .code = PAD_L2,
        .lx = 128, .ly = 128, .rx = 128, .ry = 128, .l2 = 201};
    on_input(&device, NULL);
    assert(!osk_calls); /* L2 is a real trigger, never the GPU shortcut. */
    assert(!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));

    {
        /* The shared desktop pointer (Battle.net): L3+R3 toggle the
         * keyboard once on release. L2 owns Escape; Options and R2 are
         * unmapped so the maintenance title can consume Options itself. */
        struct input_event pad = {.kind = INPUT_PAD, .connected = 1,
            .lx = 128, .ly = 128, .rx = 128, .ry = 128};
        static const unsigned sequence[] = {PAD_L2, PAD_L2 | PAD_R2, PAD_R2, 0,
            PAD_OPTIONS, 0, PAD_L3, PAD_L3 | PAD_R3, PAD_L3 | PAD_R3, PAD_R3, 0};
        text_events = escape_down = escape_up = 0;
        for (unsigned i = 0; i < sizeof(sequence) / sizeof(sequence[0]); i++)
        {
            pad.code = sequence[i];
            pointer_input(&pad, count_shortcuts, NULL);
            assert(text_events == (i >= 9));
        }
        pointer_options_escape(1);
        pad.code = PAD_OPTIONS;
        pointer_input(&pad, count_shortcuts, NULL);
        pad.code = 0;
        pointer_input(&pad, count_shortcuts, NULL);
        assert(escape_down == 2 && escape_up == 2);
        pointer_options_escape(0);
        pad.code = PAD_L3 | PAD_R3;
        pointer_input(&pad, count_text, NULL);
        pad = (struct input_event){.kind = INPUT_PAD, .lx = 128, .ly = 128, .rx = 128, .ry = 128};
        pointer_input(&pad, count_text, NULL);
        assert(text_events == 1);
        pad.connected = 1;
        pointer_input(&pad, count_text, NULL);
        assert(text_events == 1);
    }

    {
        struct ime_edit edit = {.erase = 1, .length = 2, .text = {'o', 'k'}, .enter = 1};
        route_ime(&edit);
        assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        assert(event.header.type == PS5_DESKTOP_KEY && event.key.usage == 0x2a && event.key.down);
        assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        assert(event.header.type == PS5_DESKTOP_KEY && event.key.usage == 0x2a && !event.key.down);
        assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        assert(event.header.type == PS5_DESKTOP_TEXT);
        {
            const struct ps5_desktop_text *text = (const void *)&event;
            assert(text->length == 2 && text->text[0] == 'o' && text->text[1] == 'k');
        }
        assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        assert(event.header.type == PS5_DESKTOP_KEY && event.key.usage == 0x28 && event.key.down);
        assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        assert(event.header.type == PS5_DESKTOP_KEY && event.key.usage == 0x28 && !event.key.down);
        assert(!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));

        edit = (struct ime_edit){.length = 1, .text = {'x'}};
        route_ime(&edit);
        assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        assert(event.header.type == PS5_DESKTOP_TEXT);
        assert(!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
    }

    {
        struct wine_ps5_gamepad_state state;
        uint64_t now = 2000000;
        /* XInput never has a controller; its rumble moves nothing. */
        for (unsigned i = 0; i < 4; i++)
        {
            int calls = vibration_calls;
            assert(pw_title_get_gamepad(i, &state, 1) == 1167);
            assert(pw_title_set_gamepad_vibration(i, 65535, 65535) == 1167 && vibration_calls == calls);
        }
        assert(pw_title_get_gamepad(4, &state, 1) == 160 && pw_title_get_gamepad(0, NULL, 1) == 160);
        assert(pw_title_set_gamepad_vibration(4, 1, 1) == 160);
        assert(pw_title_set_gamepad_vibration(0, 65536, 1) == 160);
        pw_title_enable_gamepad(0);

        /* The buttons are WoW's alone; the touchpad is the mouse. */
        device = (struct input_event){.kind = INPUT_PAD, .connected = 1, .code = PAD_CROSS,
            .lx = 0, .ly = 128, .rx = 255, .ry = 128};
        pointer_init(PS5_DESKTOP_WIDTH, PS5_DESKTOP_HEIGHT);
        route_pad(&device, now, NULL);
        pointer_frame(now, on_pointer, NULL);
        pointer_frame(now + 16000, on_pointer, NULL);
        assert(!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        assert(pad_buttons() == WOW_CROSS && usb_input[1] == 0 && usb_input[3] == 255);
        device.lx = device.rx = 128;
        device.code |= PAD_TOUCHPAD;
        device.touches = 1; device.touch_id = 1; device.touch_x = 200; device.touch_y = 200;
        route_pad(&device, now + 2, NULL);
        assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0) && event.mouse.down);
        device.touch_x += 40; /* past the press slack: a drag */
        route_pad(&device, now + 3, NULL);
        assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        assert(event.mouse.kind == (PS5_DESKTOP_MOUSE_MOVE | PS5_TITLE_MOUSE_RELATIVE));
        assert(event.mouse.x == 40 && !event.mouse.y);
        device.touches = 0;
        route_pad(&device, now + 4, NULL);
        assert(!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        device.touches = 1; device.touch_x = 1500; device.touch_y = 600;
        route_pad(&device, now + 5, NULL); /* Lift/re-touch rebases even with the same id. */
        assert(!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        device.touch_id = 2; device.touch_x = 100; device.touch_y = 100;
        route_pad(&device, now + 6, NULL); /* Replacement finger also rebases. */
        assert(!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        device.touch_x -= 70; device.touch_y += 30;
        route_pad(&device, now + 7, NULL);
        assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        assert(event.mouse.kind == (PS5_DESKTOP_MOUSE_MOVE | PS5_TITLE_MOUSE_RELATIVE));
        assert(event.mouse.x == -124 && event.mouse.y == 44);
        route_pad(&device, now + 8, NULL); /* Replaying the cached sample must not move. */
        assert(!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        device.code = PAD_CROSS; device.touches = 0;
        route_pad(&device, now + 9, NULL);
        assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0) && !event.mouse.down);
        assert(event.mouse.kind == (PS5_DESKTOP_MOUSE_BUTTON | PS5_TITLE_MOUSE_RELATIVE));
        /* A press is always left: WoW's movie can use this one escape hatch. */
        device.touches = 1; device.code |= PAD_TOUCHPAD;
        route_pad(&device, now + 10, NULL);
        assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        assert(event.mouse.kind == (PS5_DESKTOP_MOUSE_BUTTON | PS5_TITLE_MOUSE_RELATIVE));
        assert(event.mouse.button == PS5_DESKTOP_BUTTON_LEFT && event.mouse.down);
        device.touch_x += 40; device.touch_y -= 30; /* past the press slack */
        route_pad(&device, now + 11, NULL);
        assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        assert(event.mouse.kind == (PS5_DESKTOP_MOUSE_MOVE | PS5_TITLE_MOUSE_RELATIVE));
        assert(event.mouse.x == 40 && event.mouse.y == -20);
        device.touches = 0; device.code = PAD_CROSS;
        route_pad(&device, now + 12, NULL);
        assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0) && !event.mouse.down);
        route_pad(&device, now + 1000000, NULL);
        assert(!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        device.touches = 1; device.touch_id = 3; device.touch_x = 500; device.touch_y = 500;
        route_pad(&device, now + 1000001, NULL);
        assert(!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        device.touch_x += 20; device.touch_y += 40;
        route_pad(&device, now + 1000002, NULL);
        assert(pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));
        assert(event.mouse.kind == (PS5_DESKTOP_MOUSE_MOVE | PS5_TITLE_MOUSE_RELATIVE));
        assert(event.mouse.x == 24 && event.mouse.y == 64);
        device.touches = 0; device.code = 0;
        route_pad(&device, now + 1100000, NULL);
        assert(!pw_title_read_input(&event, sizeof(event), 0, 0, 0, 0));

        /* Short chord opens OSK only on release; both thumb buttons remain
         * swallowed, other buttons/triggers are unchanged before OSK opens. */
        now += 4000000;
        device.code = PAD_L3;
        route_pad(&device, now, NULL);
        assert(!pad_buttons());
        device.code |= PAD_R3 | PAD_CROSS;
        device.l2 = 255; device.lx = 0;
        route_pad(&device, now + 4000, NULL);
        assert(!osk_calls && !osk_open);
        assert(pad_buttons() == WOW_CROSS && usb_input[5] == 255);
        device.code = PAD_R3;
        route_pad(&device, now + 8000, NULL);
        assert(!osk_calls && !osk_open);
        route_pad(&device, now + 48000, NULL);
        assert(osk_calls == 1 && osk_open);
        assert(!strcmp(logged_line, "title pad chord action=osk"));
        assert(!pad_buttons() && !usb_input[5] && usb_input[1] == 128);
        osk_open = 0;
        device.code = 0;
        route_pad(&device, now + 52000, NULL);
        device.code = PAD_L3;
        route_pad(&device, now + 60000, NULL);
        route_pad(&device, now + 140000, NULL);
        assert(pad_buttons() == WOW_L3);
        device.code = 0;
        route_pad(&device, now + 144000, NULL);
        device.code = PAD_R3;
        route_pad(&device, now + 148000, NULL);
        device.code = 0;
        route_pad(&device, now + 152000, NULL);
        assert(pad_buttons() == WOW_R3);
        route_pad(&device, now + 232000, NULL);
        assert(!pad_buttons());
        device.connected = 0;
        route_pad(&device, now + 236000, NULL);
        assert(!gamepad_connected && !pad_buttons());

        /* Hardware cursor: shown on motion, hidden after 3 s idle, shown
         * again on motion; gamepad use alone does not hide it. */
        {
            static uint32_t image[2 * CURSOR_SLOT_BYTES / sizeof(uint32_t)];
            uint64_t t = now + 300000000ull;
            cursor_image = image;
            cursor_open = 1;
            pointer_set_position(100, 100);
            cursor_update(t);
            assert(cursor_shown);
            cursor_update(t + 2999999);
            assert(cursor_shown);
            cursor_update(t + 3000000);
            assert(!cursor_shown);
            pointer_set_position(101, 100);
            cursor_update(t + 3000001);
            assert(cursor_shown);
            cursor_update(t + 3000003);
            assert(cursor_shown);
            cursor_update(t + 6000001);
            assert(!cursor_shown);
            cursor_image = NULL;
        }
    }
    test_cursor_shapes();
    test_voice_routing();
    test_voice_in_box();
    test_touchpad_gestures();
    test_touchpad_mouse_off();
    test_cursor_jump();
    test_text_focus();
    test_dualsense();
    test_sensor_clock();
    test_reconnect();
    test_rumble_again();
    test_rumble_stop();
    test_pad_report();
    puts("runtime GPU input queue/routing/DualSense/IME: PASS");
    return 0;
}

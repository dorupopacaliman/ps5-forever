/* As WoWPS5 does, read devices on a 4 ms native worker and send hardware
 * input only from a Wine message-pump thread. No compositor is linked here. */
#include <stdio.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#if defined(__PROSPERO__)
#include <ps5platform/kernel.h>
#endif
#include <wine/ps5_title_input.h>
#include <wine/ps5_title_gamepad.h>
#include "../../title/input.h"
#include "../../title/pointer.h"
#include "../../title/ime.h"
#include "../../title/cursor-arrow.h"
#include "../../title/voice.h"
#include "../localproc/psmkit-io.h"
#include "forever-menu-settings.h"

#define INPUT_QUEUE_SIZE 256

#define CURSOR_SLOT_BYTES (64u * 1024u)
#define CURSOR_IMAGE_SIDE 64u
/* Exported by the VideoOut WSI in the linked RADV archive. An unopened output
 * returns 1, so the input tick can retry after RADV creates its display. The
 * position is in the given coordinate space; RADV scales it to its scanout. */
int wsi_videoout_cursor_set(const uint32_t *image, int hotspot_x, int hotspot_y);
int wsi_videoout_cursor_position(int x, int y, int space_width, int space_height);
int wsi_videoout_cursor_disable(void);

static uint32_t *cursor_image;
/* Only the input worker accesses direct memory/WSI. Wine's GUI thread copies
 * a complete pending frame under this lock; it never writes the live slot. */
static pthread_mutex_t cursor_lock = PTHREAD_MUTEX_INITIALIZER;
static union
{
    struct ps5_desktop_cursor_shape shape;
    unsigned char bytes[PS5_DESKTOP_MAX_MESSAGE];
} cursor_pending;
static int cursor_pending_dirty, cursor_visible = 1, cursor_ready;
static unsigned cursor_slot, cursor_next_slot;
static int cursor_hotspot_x, cursor_hotspot_y;

int pw_title_set_cursor(const void *message, unsigned size)
{
    if (!ps5_desktop_cursor_shape_valid(message, size)) return 0;
    pthread_mutex_lock(&cursor_lock);
    if (cursor_pending.shape.header.size != size || memcmp(&cursor_pending, message, size))
    {
        memcpy(&cursor_pending, message, size);
        cursor_pending_dirty = 1;
    }
    pthread_mutex_unlock(&cursor_lock);
    return 1;
}

/* RADV's VideoOut position function uses these fixed scanout dimensions too
 * (0001-videoout-hdr10-and-immediate.patch), independently of render extent.
 * Desktop shapes are 1080p; clamp a uniform integer enlargement to the plane. */
#define CURSOR_SCANOUT_WIDTH 3840u
#define CURSOR_SCANOUT_HEIGHT 2160u
static void cursor_render_shape(uint32_t *image, const struct ps5_desktop_cursor_shape *shape)
{
    unsigned scale = CURSOR_SCANOUT_WIDTH / PS5_DESKTOP_WIDTH;
    unsigned sy = CURSOR_SCANOUT_HEIGHT / PS5_DESKTOP_HEIGHT;
    if (scale > sy) scale = sy;
    if (!scale) scale = 1;
    if (scale > CURSOR_IMAGE_SIDE / shape->width) scale = CURSOR_IMAGE_SIDE / shape->width;
    if (scale > CURSOR_IMAGE_SIDE / shape->height) scale = CURSOR_IMAGE_SIDE / shape->height;
    memset(image, 0, CURSOR_SLOT_BYTES);
    for (unsigned y = 0; y < shape->height * scale; y++)
        for (unsigned x = 0; x < shape->width * scale; x++)
            image[y * CURSOR_IMAGE_SIDE + x] = shape->pixels[(y / scale) * shape->width + x / scale];
    cursor_hotspot_x = shape->hotspot_x * (int)scale;
    cursor_hotspot_y = shape->hotspot_y * (int)scale;
}

static void cursor_build_image(uint32_t *image)
{
    memset(image, 0, CURSOR_SLOT_BYTES);
    for (unsigned y = 0; y < PS5_CURSOR_HEIGHT; y++)
        for (unsigned x = 0; x < PS5_CURSOR_WIDTH; x++)
        {
            char pixel = ps5_cursor_arrow[y][x];
            if (pixel != ' ') image[y * CURSOR_IMAGE_SIDE + x] =
                pixel == '#' ? 0xff000000u : 0xffffffffu;
        }
}

#if defined(__PROSPERO__)
static void cursor_flush(void *memory)
{
    for (size_t i = 0; i < CURSOR_SLOT_BYTES; i += 64)
        __asm__ volatile("clflush (%0)" : : "r"((uint8_t *)memory + i) : "memory");
    __asm__ volatile("mfence" ::: "memory");
}

static int cursor_allocate(void)
{
    int64_t physical = -1;
    int result = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(),
        2 * CURSOR_SLOT_BYTES, CURSOR_SLOT_BYTES, PS5_KERNEL_DIRECT_TYPE_CPU, &physical);
    if (!result)
        result = sceKernelMapDirectMemory((void **)&cursor_image, 2 * CURSOR_SLOT_BYTES,
            PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE |
            PS5_KERNEL_PROT_GPU_READ | PS5_KERNEL_PROT_GPU_WRITE,
            0, physical, CURSOR_SLOT_BYTES);
    if (result)
    {
        io_log("title cursor direct memory failed status=%#x", (unsigned)result);
        return result;
    }
    cursor_build_image(cursor_image);
    cursor_flush(cursor_image);
    io_log("title cursor image=%p bytes=%u format=linear-AARRGGBB", cursor_image,
           2 * CURSOR_SLOT_BYTES);
    return 0;
}
#else
static void cursor_flush(void *memory) { (void)memory; }
static int cursor_allocate(void)
{
    return 0;
}
#endif

/* The cursor plane is hidden after CURSOR_IDLE_US without pointer motion, so a
 * static arrow does not sit on an OLED panel; the next motion shows it again. */
static void cursor_update(uint64_t now_us)
{
    static int last_x = -1, last_y = -1, hidden;
    static uint64_t moved_us;
    int x, y;
    uint32_t *image;
    if (!cursor_image) return;
    pointer_position(&x, &y);
    if (x != last_x || y != last_y || !moved_us)
    {
        last_x = x;
        last_y = y;
        moved_us = now_us;
    }
    pthread_mutex_lock(&cursor_lock);
    if (cursor_pending_dirty)
    {
        if (!cursor_visible && cursor_pending.shape.visible) moved_us = now_us;
        cursor_visible = cursor_pending.shape.visible;
        cursor_ready = 0;
        if (cursor_visible)
        {
            cursor_next_slot = 1 - cursor_slot;
            image = (uint32_t *)((uint8_t *)cursor_image + cursor_next_slot * CURSOR_SLOT_BYTES);
            cursor_render_shape(image, &cursor_pending.shape);
            cursor_flush(image);
            cursor_ready = 1;
        }
        cursor_pending_dirty = 0;
    }
    if (!cursor_visible || now_us - moved_us >= CURSOR_IDLE_US)
    {
        if (!hidden && !wsi_videoout_cursor_disable()) hidden = 1;
    }
    else
    {
        unsigned slot = cursor_ready ? cursor_next_slot : cursor_slot;
        image = (uint32_t *)((uint8_t *)cursor_image + slot * CURSOR_SLOT_BYTES);
        if (!wsi_videoout_cursor_set(image, cursor_hotspot_x, cursor_hotspot_y))
        {
            cursor_slot = slot;
            cursor_ready = hidden = 0;
            /* Pointer position is the click hotspot, never the image origin. */
            wsi_videoout_cursor_position(x, y, PS5_DESKTOP_WIDTH, PS5_DESKTOP_HEIGHT);
        }
    }
    pthread_mutex_unlock(&cursor_lock);
}
static pthread_mutex_t input_lock = PTHREAD_MUTEX_INITIALIZER;
static union ps5_title_input queue[INPUT_QUEUE_SIZE];
static unsigned first, count;
#define VOICE_QUEUE_SIZE 64
/* Voice edits are transactions, not hardware state. Never evict them when
 * the best-effort device queue resets: retry admission instead of losing text. */
static union ps5_title_input voice_queue[VOICE_QUEUE_SIZE];
static unsigned voice_first, voice_count;
static atomic_int voice_queue_reset;
static int reset_pending, user;
static int cursor_x = PS5_DESKTOP_WIDTH / 2, cursor_y = PS5_DESKTOP_HEIGHT / 2;
static int usb_mouse;
static int cursor_changed;
static atomic_int reset_requested;
/* Counts for the 10 s "title input" klog line: events queued by the device
 * thread, taken by Wine, and resets (overflow or contention). */
static atomic_uint stat_queued, stat_read, stat_resets;
static atomic_uint voice_overlay_recording;
static unsigned voice_overlay_sequence;

/* Zero is the entire hidden fast path on the native present thread. */
unsigned pw_title_voice_overlay(void)
{
    return atomic_load_explicit(&voice_overlay_recording, memory_order_relaxed);
}

/* As WoWPS5 does, retain a real XInput snapshot beside the desktop queue.
 * This separate lock never covers queue/Wine calls. Only GetState refreshes
 * the one-second mode lease; discovery/capabilities queries do not. */
static pthread_mutex_t gamepad_lock = PTHREAD_MUTEX_INITIALIZER;
static struct wine_ps5_gamepad_state gamepad;
static int gamepad_connected, gamepad_enabled = 1;
static unsigned vibration_left, vibration_right;
static int rumble_pending;
static atomic_int gamepad_active = 1;
static atomic_uint_fast64_t gamepad_poll_us;
static struct input_event pad_sample = {.kind = INPUT_PAD, .lx = 128, .ly = 128, .rx = 128, .ry = 128};
static unsigned chord_previous, chord_pending, chord_swallowed, chord_taps;
static uint64_t chord_at[2], chord_tap_until[2];
static int osk_chord_active, osk_chord_dropping;
static uint64_t osk_chord_drop_at;
static int touch_active;
static uint8_t touch_id;
static uint16_t touch_y;
/* Menu "Touchpad mouse in WoW". Off leaves the touchpad to add-ons: no
 * motion or clicks; a press holds the numpad key of the quarter the finger
 * is in (7 9 / 1 3), as Steam Input's touchpad-corner layouts send it,
 * since XInput carries neither the touchpad nor its finger. */
static int touchpad_mouse = 1;
/* Selected before Wine starts, immutable for this game session. */
static int dualsense;
static uint8_t usb_input[64] = {1, 128, 128, 128, 128, 0, 0, 0, 8, [33] = 128, [37] = 128};
static uint32_t usb_sequence;

/* What the current touchpad press is, decided as it goes down. With the
 * touchpad mouse on, a two-finger press in DualSense mode is WoW's own
 * touchpad button (PADBACK, its Focus UI). The PS5 keeps Create to itself. */
enum { TOUCH_PRESS_NONE, TOUCH_PRESS_CLICK, TOUCH_PRESS_GAME };
static int touch_press;

int pw_dualsense_enabled(void) { return dualsense; }
#define TOUCHPAD_MID_X 960 /* DualSense touchpad: 1920 x 1080 */
#define TOUCHPAD_MID_Y 540
static unsigned corner_key; /* HID usage held for this press, or 0 */
static uint16_t corner_x = TOUCHPAD_MID_X, corner_y = TOUCHPAD_MID_Y;

_Static_assert(sizeof(struct wine_ps5_gamepad_state) == 16, "XInput state ABI");
int scePadSetVibration(int handle, const void *motors);
int scePadSetVibrationMode(int handle, int mode);
enum { PAD_VIBRATION_COMPATIBLE = 2 };

static uint64_t input_now_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

static int gamepad_mode(uint64_t now)
{
    uint64_t polled = atomic_load(&gamepad_poll_us);
    return atomic_load(&gamepad_active) && polled && now >= polled && now - polled < 1000000;
}

static int16_t gamepad_axis(unsigned value, int invert)
{
    int offset = (int)value - 128;
    /* Neutral tolerance and asymmetric full range, as WoWPS5 does. */
    int result = offset >= -1 && offset <= 1 ? 0 :
                 offset < 0 ? offset * 256 : offset * 32767 / 127;
    if (invert) result = result == -32768 ? 32767 : -result;
    return result;
}

static void pack_contact(uint8_t *p, int active, unsigned id, unsigned x, unsigned y)
{
    if (!active) { p[0] = 0x80; p[1] = p[2] = p[3] = 0; return; }
    if (x > 1919) x = 1919;
    if (y > 1079) y = 1079;
    p[0] = id & 127;
    p[1] = x;
    p[2] = (x >> 8) | (y << 4);
    p[3] = y >> 4;
}

static void pack_sensor(uint8_t *p, float value)
{
    int sample = value != value ? 0 : value > 32767 ? 32767 : value < -32768 ? -32768 : (int)value;
    p[0] = sample;
    p[1] = (uint16_t)sample >> 8;
}

/* DualSense USB report 1. Offsets include the report ID. The calibration
 * feature advertises 16 counts per degree/s and 8192 per g. */
static void pack_dualsense(const struct input_event *s, unsigned buttons)
{
    static const uint8_t hats[16] = {8,0,2,1,4,8,3,8,6,7,8,8,5,8,8,8};
    uint8_t *p = usb_input;
    static const struct input_event neutral = {.lx = 128, .ly = 128, .rx = 128, .ry = 128};
    if (!s->connected)
    {
        s = &neutral;
        buttons = 0;
    }
    p[1] = s->lx; p[2] = s->ly; p[3] = s->rx; p[4] = s->ry;
    p[5] = s->l2; p[6] = s->r2;
    p[8] = hats[(buttons >> 4) & 15] | (buttons & PAD_SQUARE ? 16 : 0) |
        (buttons & PAD_CROSS ? 32 : 0) | (buttons & PAD_CIRCLE ? 64 : 0) |
        (buttons & PAD_TRIANGLE ? 128 : 0);
    p[9] = (buttons & PAD_L1 ? 1 : 0) | (buttons & PAD_R1 ? 2 : 0) |
        (buttons & PAD_L2 ? 4 : 0) | (buttons & PAD_R2 ? 8 : 0) |
        (buttons & PAD_CREATE ? 16 : 0) | (buttons & PAD_OPTIONS ? 32 : 0) |
        (buttons & PAD_L3 ? 64 : 0) | (buttons & PAD_R3 ? 128 : 0);
    p[10] = (!touchpad_mouse || touch_press == TOUCH_PRESS_GAME) && (buttons & PAD_TOUCHPAD) ? 2 : 0;
    for (unsigned i = 0; i < 3; i++)
    {
        pack_sensor(p + 16 + 2*i, s->angular_velocity[i] * (16.f * 57.29578f));
        pack_sensor(p + 22 + 2*i, s->acceleration[i] * 8192.f);
    }
    uint32_t ticks = (uint32_t)s->pad_timestamp * 3u;
    memcpy(p + 28, &ticks, sizeof(ticks)); /* both targets little endian */
    pack_contact(p + 33, !touchpad_mouse && s->touches >= 1, s->touch_id, s->touch_x, s->touch_y);
    pack_contact(p + 37, !touchpad_mouse && s->touches == 2, s->touch2_id, s->touch2_x, s->touch2_y);
}

static void gamepad_update(const struct input_event *sample, unsigned buttons)
{
    static const uint32_t native[] = {PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_OPTIONS, PAD_CREATE,
        PAD_L3, PAD_R3, PAD_L1, PAD_R1, PAD_CROSS, PAD_CIRCLE, PAD_SQUARE, PAD_TRIANGLE};
    static const uint16_t xbox[] = {1, 2, 4, 8, 0x10, 0x20, 0x40, 0x80, 0x100, 0x200,
        0x1000, 0x2000, 0x4000, 0x8000};
    struct wine_ps5_gamepad next = {0};
    pthread_mutex_lock(&gamepad_lock);
    if (dualsense)
    {
        if (!sample->connected)
        {
            vibration_left = vibration_right = 0;
            rumble_pending = 0;
        }
        pack_dualsense(sample, buttons);
        gamepad_connected = sample->connected;
        pthread_mutex_unlock(&gamepad_lock);
        return;
    }
    if (sample->connected && gamepad_enabled)
    {
        for (unsigned i = 0; i < sizeof(native) / sizeof(native[0]); i++)
            if (buttons & native[i]) next.buttons |= xbox[i];
        next.left_trigger = sample->l2;
        next.right_trigger = sample->r2;
        next.lx = gamepad_axis(sample->lx, 0);
        next.ly = gamepad_axis(sample->ly, 1);
        next.rx = gamepad_axis(sample->rx, 0);
        next.ry = gamepad_axis(sample->ry, 1);
    }
    if (gamepad_connected != sample->connected || memcmp(&next, &gamepad.pad, sizeof(next)))
    {
        gamepad.pad = next;
        if (!++gamepad.packet) ++gamepad.packet;
    }
    gamepad_connected = sample->connected;
    pthread_mutex_unlock(&gamepad_lock);
}

unsigned pw_title_get_gamepad(unsigned index, struct wine_ps5_gamepad_state *out, int poll)
{
    unsigned result;
    if (index >= 4 || !out) return 160; /* ERROR_BAD_ARGUMENTS */
    if (dualsense) return 1167;
    if (!index && poll) atomic_store(&gamepad_poll_us, input_now_us());
    pthread_mutex_lock(&gamepad_lock);
    result = !index && gamepad_connected ? 0 : 1167;
    if (!result) *out = gamepad;
    pthread_mutex_unlock(&gamepad_lock);
    return result;
}

static int gamepad_vibration(unsigned left, unsigned right)
{
    uint8_t motors[2] = {left >> 8, right >> 8};
    int handle = input_pad_handle();
    if (handle < 0) return 50;
    int rc = scePadSetVibration(handle, motors);
    if (dualsense)
    {
        /* Only the input thread submits DualSense rumble. Bound diagnostics. */
        static unsigned logged, errors;
        if (logged < 12 || (rc < 0 && errors < 4))
        {
            logged++;
            if (rc < 0) errors++;
            io_log("title pad rumble left=%u right=%u rc=%#x",
                   (unsigned)motors[0], (unsigned)motors[1], (unsigned)rc);
        }
    }
    return rc >= 0 ? 0 : 50;
}

/* Public ScePadTriggerEffectParam ABI (Steamworks isteamdualsense.h).
 * Modes 4 and 6 take ten individual strengths, mode 2 takes two stops. */
struct trigger_command { uint32_t mode, reserved; uint8_t data[48]; };
struct trigger_effect { uint8_t mask, reserved[7]; struct trigger_command side[2]; };
_Static_assert(sizeof(struct trigger_effect) == 120, "trigger ABI");
int scePadSetTriggerEffect(int handle, const struct trigger_effect *effect);
int scePadSetLightBar(int handle, const void *color);
int scePadSetMotionSensorState(int handle, int enabled);

/* Convert the USB zone mask and packed 3-bit levels. Unknown and off
 * effects leave the zeroed command in off mode, releasing the actuator. */
static void unpack_trigger(struct trigger_command *command, const uint8_t *effect)
{
    unsigned zones = (effect[1] | (effect[2] << 8)) & 0x3ff;
    if (!zones) return;
    if (effect[0] == 0x25)
    {
        unsigned first = 0, last = 9;
        while (!(zones & (1u << first))) first++;
        while (!(zones & (1u << last))) last--;
        if (first < 2 || last > 8 || first >= last || zones != ((1u << first) | (1u << last))) return;
        command->mode = 2;
        command->data[0] = first;
        command->data[1] = last;
        command->data[2] = 1 + (effect[3] & 7);
    }
    else if (effect[0] == 0x21 || effect[0] == 0x26)
    {
        uint32_t levels;
        memcpy(&levels, effect + 3, sizeof(levels));
        unsigned vibrating = effect[0] == 0x26;
        command->mode = vibrating ? 6 : 4;
        if (vibrating) command->data[0] = effect[9];
        for (unsigned i = 0; i < 10; i++)
            if (zones & (1u << i)) command->data[i + vibrating] = 1 + ((levels >> (3*i)) & 7);
    }
}

/* Called on the parent's native service thread. Never wait for IPC while
 * holding gamepad_lock. Input stays neutral during a disconnect. */
int pw_pad_exchange(uint8_t *input, const uint8_t *output)
{
    if (!dualsense || !!input == !!output || (output && output[0] != 2)) return -1;
    pthread_mutex_lock(&gamepad_lock);
    if (input)
    {
        memcpy(input, usb_input, 64);
        input[7] = ++usb_sequence;
        memcpy(input + 12, &usb_sequence, sizeof(usb_sequence));
    }
    else if (gamepad_connected)
    {
        /* SDL sends the full rumble state on each USB effects report.
         * Clearing both emulation bits is a stop, even without bit 1.
         * Apply on the pad thread so voice and HID have one motor writer. */
        int rumble = (output[1] & 1) || (output[39] & 4);
        unsigned left = rumble ? output[4] * 257u : 0;
        unsigned right = rumble ? output[3] * 257u : 0;
        if (left != vibration_left || right != vibration_right || rumble)
        {
            vibration_left = left;
            vibration_right = right;
            rumble_pending = 1;
        }
        if (output[1] & 12)
        {
            struct trigger_effect effect = {0};
            if (output[1] & 8) { effect.mask |= 1; unpack_trigger(&effect.side[0], output + 22); }
            if (output[1] & 4) { effect.mask |= 2; unpack_trigger(&effect.side[1], output + 11); }
            scePadSetTriggerEffect(input_pad_handle(), &effect);
        }
        if (output[2] & 4)
        {
            uint8_t color[4] = {output[45], output[46], output[47], 0};
            scePadSetLightBar(input_pad_handle(), color);
        }
    }
    pthread_mutex_unlock(&gamepad_lock);
    return 0;
}

unsigned pw_title_set_gamepad_vibration(unsigned index, unsigned left, unsigned right)
{
    unsigned result;
    if (index >= 4 || left > 65535 || right > 65535) return 160;
    if (dualsense) return 1167;
    pthread_mutex_lock(&gamepad_lock);
    result = !index && gamepad_connected ? 0 : 1167;
    if (!result)
    {
        vibration_left = left;
        vibration_right = right;
        if (gamepad_enabled) result = gamepad_vibration(left, right);
    }
    pthread_mutex_unlock(&gamepad_lock);
    return result;
}

void pw_title_enable_gamepad(int enabled)
{
    pthread_mutex_lock(&gamepad_lock);
    if (dualsense) { pthread_mutex_unlock(&gamepad_lock); return; }
    gamepad_enabled = !!enabled;
    atomic_store(&gamepad_active, gamepad_enabled);
    if (!enabled)
    {
        struct wine_ps5_gamepad neutral = {0};
        if (memcmp(&neutral, &gamepad.pad, sizeof(neutral)))
        {
            gamepad.pad = neutral;
            if (!++gamepad.packet) ++gamepad.packet;
        }
    }
    if (gamepad_connected)
        gamepad_vibration(enabled ? vibration_left : 0, enabled ? vibration_right : 0);
    pthread_mutex_unlock(&gamepad_lock);
}

static void enqueue(const void *message)
{
    const struct ps5_desktop_header *header = message;
    /* The device thread never waits for the consumer. Treat contention like
     * overflow, releasing delivered state before the next consumed event. */
    if (pthread_mutex_trylock(&input_lock))
    {
        atomic_store(&reset_requested, 1);
        atomic_fetch_add(&stat_resets, 1);
        return;
    }
    /* Drop the oldest prefix (the entire stale queue) on overflow. A reset
     * precedes the retained suffix so a discarded key/button up cannot leave
     * Wine stuck down. No capacity wait or I/O while holding the mutex. */
    if (atomic_exchange(&reset_requested, 0) || count == INPUT_QUEUE_SIZE)
    {
        first = count = 0;
        reset_pending = 1;
    }
    memcpy(&queue[(first + count++) % INPUT_QUEUE_SIZE], message, header->size);
    atomic_fetch_add(&stat_queued, 1);
    pthread_mutex_unlock(&input_lock);
}

static int voice_admit(const struct ps5_desktop_voice_edit *edit)
{
    if (pthread_mutex_trylock(&input_lock)) return 0;
    if (atomic_exchange(&voice_queue_reset, 0)) voice_first = voice_count = 0;
    if (voice_count == VOICE_QUEUE_SIZE) { pthread_mutex_unlock(&input_lock); return 0; }
    memcpy(&voice_queue[(voice_first + voice_count++) % VOICE_QUEUE_SIZE], edit, edit->header.size);
    atomic_fetch_add(&stat_queued, 1);
    pthread_mutex_unlock(&input_lock);
    return 1;
}

/* WoW can warp the cursor to the middle of the screen on a click, for
 * example when it hands control back to the gamepad. If nothing else moved
 * the cursor since the press, put it back once the button is up. A camera
 * drag never gets here: it moves, and WoW restores the cursor itself. */
#define CLICK_WARP_DISTANCE 48
#define CLICK_WARP_SETTLE_US 50000
#define CLICK_WARP_WATCH_US 400000
static struct click_watch
{
    enum { CLICK_IDLE, CLICK_PRESSED, CLICK_WATCHED } state;
    int x, y, seen;
    uint64_t pressed, released;
} click_watch;

static void click_watch_event(const union ps5_title_input *event)
{
    const struct ps5_desktop_mouse *mouse = &event->mouse;
    if (event->header.type != PS5_DESKTOP_MOUSE && event->header.type != PS5_TITLE_INPUT_RESET) return;
    if (event->header.type == PS5_TITLE_INPUT_RESET || mouse->button != PS5_DESKTOP_BUTTON_LEFT ||
        (mouse->kind & ~PS5_TITLE_MOUSE_RELATIVE) != PS5_DESKTOP_MOUSE_BUTTON)
        click_watch.state = CLICK_IDLE;
    else if (mouse->down)
        click_watch = (struct click_watch){.state = CLICK_PRESSED, .pressed = input_now_us()};
    else click_watch.released = input_now_us();
}

/* Called with the queue drained. Returns 1 with the move back in out. */
static int click_watch_idle(union ps5_title_input *out, int *seen)
{
    uint64_t now;
    if (click_watch.state == CLICK_IDLE) return 0;
    if (click_watch.state == CLICK_PRESSED)
    {
        /* Wine has every earlier move, and WoW has not seen the press yet. */
        click_watch.x = cursor_x;
        click_watch.y = cursor_y;
        click_watch.state = CLICK_WATCHED;
        return 0;
    }
    now = input_now_us();
    if (abs(cursor_x - PS5_DESKTOP_WIDTH / 2) > 4 ||
        (abs(cursor_x - click_watch.x) <= CLICK_WARP_DISTANCE &&
         abs(cursor_y - click_watch.y) <= CLICK_WARP_DISTANCE))
    {
        if (click_watch.released && now - click_watch.released > CLICK_WARP_WATCH_US)
            click_watch.state = CLICK_IDLE;
        return 0;
    }
    *seen = !click_watch.seen;
    click_watch.seen = 1;
    if (!click_watch.released || now - click_watch.released < CLICK_WARP_SETTLE_US) return 0;
    out->mouse = (struct ps5_desktop_mouse){.header = {PS5_DESKTOP_MOUSE, sizeof(out->mouse)},
        .kind = PS5_DESKTOP_MOUSE_MOVE, .x = click_watch.x, .y = click_watch.y};
    click_watch.state = CLICK_IDLE;
    return 1;
}

int pw_title_read_input(union ps5_title_input *out, unsigned capacity,
                        int x, int y, int width, int height)
{
    int result = 0, seen = 0, restored = 0;
    struct click_watch watch;
    static unsigned logged;
    if (capacity < sizeof(*out)) return 0;
    pthread_mutex_lock(&input_lock);
    if (atomic_exchange(&voice_queue_reset, 0)) voice_first = voice_count = 0;
    if (atomic_exchange(&reset_requested, 0))
    {
        first = count = 0;
        reset_pending = 1;
    }
    if (width > 0 && height > 0)
    {
        int next_x = (int)((int64_t)x * PS5_DESKTOP_WIDTH / width);
        int next_y = (int)((int64_t)y * PS5_DESKTOP_HEIGHT / height);
        if (next_x != cursor_x || next_y != cursor_y)
        {
            cursor_x = next_x;
            cursor_y = next_y;
            cursor_changed = 1;
        }
    }
    if (reset_pending)
    {
        out->header = (struct ps5_desktop_header){PS5_TITLE_INPUT_RESET, sizeof(out->header)};
        reset_pending = 0;
        result = 1;
    }
    else if (voice_count)
    {
        memcpy(out, &voice_queue[voice_first], voice_queue[voice_first].header.size);
        voice_first = (voice_first + 1) % VOICE_QUEUE_SIZE;
        voice_count--;
        result = 1;
        atomic_fetch_add(&stat_read, 1);
    }
    else if (count)
    {
        memcpy(out, &queue[first], queue[first].header.size);
        first = (first + 1) % INPUT_QUEUE_SIZE;
        count--;
        result = 1;
        atomic_fetch_add(&stat_read, 1);
    }
    if (result) click_watch_event(out);
    else result = restored = click_watch_idle(out, &seen);
    watch = click_watch;
    x = cursor_x;
    y = cursor_y;
    pthread_mutex_unlock(&input_lock);
    if ((seen || restored) && logged < 64)
    {
        logged++;
        io_log("title cursor centred by the game home=%d,%d at=%d,%d since_press_ms=%u down=%d restored=%d",
               watch.x, watch.y, x, y, (unsigned)((input_now_us() - watch.pressed) / 1000),
               !watch.released, restored);
    }
    return result;
}

static void relative_motion(int dx, int dy)
{
    struct ps5_desktop_mouse mouse = {
        .header = {PS5_DESKTOP_MOUSE, sizeof(mouse)},
        .kind = PS5_DESKTOP_MOUSE_MOVE | PS5_TITLE_MOUSE_RELATIVE,
        .x = dx, .y = dy,
    };
    enqueue(&mouse);
}

static void relative_wheel(int dy)
{
    struct ps5_desktop_mouse mouse = {
        .header = {PS5_DESKTOP_MOUSE, sizeof(mouse)},
        .kind = PS5_DESKTOP_MOUSE_WHEEL | PS5_TITLE_MOUSE_RELATIVE,
        .wheel_y = dy,
    };
    enqueue(&mouse);
}

static void relative_click(unsigned button)
{
    struct ps5_desktop_mouse mouse = {
        .header = {PS5_DESKTOP_MOUSE, sizeof(mouse)},
        .kind = PS5_DESKTOP_MOUSE_BUTTON | PS5_TITLE_MOUSE_RELATIVE,
        .button = button, .down = 1,
    };
    enqueue(&mouse);
    mouse.down = 0;
    enqueue(&mouse);
}

/* Two fingers scroll; a short, still two-finger touch is a right click.
 * After it, one finger stays still briefly so a staggered lift does not
 * nudge the cursor, and for the rest of a session that scrolled. */
#define TOUCH_TAP_US 250000
#define TOUCH_TAP_MOVE 40
#define TOUCH_SCROLL_UNITS 60
#define TOUCH_LIFT_GRACE_US 80000
static struct touch_session
{
    int active, scrolled;
    int two, two_pressed, two_moved, two_scrolled, scroll;
    uint64_t two_began, two_ended;
    uint16_t origin_x, origin_y;
} touch_session;

/* A finger at rest still wobbles by a few units. The cursor trails the
 * finger by this radius (about 0.25 mm, as libinput's hysteresis does), so
 * wobble inside the circle moves nothing. In sixteenths of a touch unit. */
#define TOUCH_FINE 16
#define TOUCH_REST_RADIUS (8 * TOUCH_FINE)
static struct { int x, y; } touch_follow;

/* The largest wobble absorbed under a finger resting half a second, for the
 * 10 s klog line. */
static struct { uint64_t since; int left, top, right, bottom, span; } touch_rest;

/* Ignore fingertip roll at the switch and briefly on release. Never
 * reverse motion already sent to Wine, even on a second click. */
#define TOUCH_PRESS_SLOP 24
#define TOUCH_RELEASE_HOLD_US 60000
static struct touch_still
{
    int held, was_pressed;
    uint16_t x, y;
    uint64_t until; /* 0: held until the finger leaves the slop */
} touch_still;

static void touch_hold(const struct input_event *event, uint64_t until)
{
    touch_still.held = 1;
    touch_still.x = event->touch_x;
    touch_still.y = event->touch_y;
    touch_still.until = until;
}

static void touch_press_edges(const struct input_event *event, int pressed, uint64_t now)
{
    if (pressed && !touch_still.was_pressed)
        touch_hold(event, 0);
    else if (!pressed && touch_still.was_pressed)
        touch_hold(event, now + TOUCH_RELEASE_HOLD_US);
    touch_still.was_pressed = pressed;
}

static int touch_still_holds(const struct input_event *event, uint64_t now)
{
    int ox, oy;
    if (!touch_still.held) return 0;
    if (touch_still.until && now >= touch_still.until) return touch_still.held = 0;
    ox = (int)event->touch_x - touch_still.x;
    oy = (int)event->touch_y - touch_still.y;
    if (ox * ox + oy * oy > TOUCH_PRESS_SLOP * TOUCH_PRESS_SLOP) return touch_still.held = 0;
    return 1;
}

static void touch_rebase(const struct input_event *event)
{
    touch_follow.x = event->touch_x * TOUCH_FINE;
    touch_follow.y = event->touch_y * TOUCH_FINE;
    touch_rest.since = 0;
}

static void touch_rested(const struct input_event *event, uint64_t now)
{
    int x = event->touch_x, y = event->touch_y;
    if (!touch_rest.since)
    {
        touch_rest.since = now;
        touch_rest.left = touch_rest.right = x;
        touch_rest.top = touch_rest.bottom = y;
    }
    if (x < touch_rest.left) touch_rest.left = x;
    if (x > touch_rest.right) touch_rest.right = x;
    if (y < touch_rest.top) touch_rest.top = y;
    if (y > touch_rest.bottom) touch_rest.bottom = y;
    if (now - touch_rest.since < 500000) return;
    x = touch_rest.right - touch_rest.left;
    y = touch_rest.bottom - touch_rest.top;
    if (x > touch_rest.span) touch_rest.span = x;
    if (y > touch_rest.span) touch_rest.span = y;
}

static int integer_root(unsigned value)
{
    unsigned root = 0;
    for (unsigned bit = 1u << 15; bit; bit >>= 1)
        if ((root + bit) * (root + bit) <= value) root += bit;
    return root;
}

/* Two cursor pixels per touch unit. */
static void touch_motion(const struct input_event *event, uint64_t now)
{
    int x = touch_follow.x, y = touch_follow.y, dx, dy, distance;
    if (touch_still_holds(event, now))
    {
        touch_rebase(event);
        return;
    }
    dx = event->touch_x * TOUCH_FINE - x;
    dy = event->touch_y * TOUCH_FINE - y;
    distance = integer_root(dx * dx + dy * dy);
    if (distance <= TOUCH_REST_RADIUS)
    {
        touch_rested(event, now);
        return;
    }
    touch_rest.since = 0;
    touch_follow.x += dx * (distance - TOUCH_REST_RADIUS) / distance;
    touch_follow.y += dy * (distance - TOUCH_REST_RADIUS) / distance;
    dx = touch_follow.x / (TOUCH_FINE / 2) - x / (TOUCH_FINE / 2);
    dy = touch_follow.y / (TOUCH_FINE / 2) - y / (TOUCH_FINE / 2);
    if (dx || dy) relative_motion(dx, dy);
}

static void touchpad_gesture(const struct input_event *event, uint64_t now)
{
    unsigned touches = event->connected ? event->touches : 0;
    int pressed = event->connected && (event->code & PAD_TOUCHPAD);
    int same, dy = 0;
    if (!touches)
    {
        /* During quick clicks the switch can close before the contact
         * arrives, or outlast it. Anchor on landing, unless already dragging. */
        if (!pressed || !touch_still.was_pressed)
            touch_still = (struct touch_still){.held = pressed, .was_pressed = pressed};
    }
    else
    {
        /* A new or replaced finger restarts any hold from where it lands. */
        if (touch_still.held && !(touch_active && touch_id == event->touch_id))
            touch_hold(event, touch_still.until);
        touch_press_edges(event, pressed, now);
    }
    if (touch_session.two && touches < 2)
    {
        if (event->connected && !touch_session.two_pressed && !touch_session.two_moved &&
            !touch_session.two_scrolled && now - touch_session.two_began <= TOUCH_TAP_US)
            relative_click(PS5_DESKTOP_BUTTON_RIGHT);
        touch_session.two = 0;
        touch_session.two_ended = now;
    }
    if (!touches)
    {
        touch_session.active = 0;
        touch_active = 0;
        return;
    }
    if (!touch_session.active) touch_session = (struct touch_session){.active = 1};
    /* As WoWPS5 does, raw relative motion makes the game see a mouse rather
     * than a cursor warp. Lifting/replacing a finger rebases without motion. */
    same = touch_active && touch_id == event->touch_id;
    if (same) dy = (int)event->touch_y - touch_y;
    else touch_rebase(event);
    if (touches >= 2)
    {
        if (!touch_session.two)
        {
            touch_session.two = 1;
            touch_session.two_began = now;
            touch_session.two_pressed = touch_session.two_moved = touch_session.two_scrolled = 0;
            touch_session.scroll = 0;
            same = 0;
        }
        if (!same)
        {
            touch_session.origin_x = event->touch_x;
            touch_session.origin_y = event->touch_y;
        }
        else
        {
            int ox = (int)event->touch_x - touch_session.origin_x;
            int oy = (int)event->touch_y - touch_session.origin_y;
            if (ox * ox + oy * oy > TOUCH_TAP_MOVE * TOUCH_TAP_MOVE) touch_session.two_moved = 1;
        }
        if (pressed) touch_session.two_pressed = 1;
        if (pressed && touch_press != TOUCH_PRESS_GAME) touch_motion(event, now);
        else touch_rebase(event);
        if (!pressed)
        {
            touch_session.scroll += dy;
            while (touch_session.scroll >= TOUCH_SCROLL_UNITS || touch_session.scroll <= -TOUCH_SCROLL_UNITS)
            {
                int sign = touch_session.scroll > 0 ? 1 : -1;
                relative_wheel(sign * 120);
                touch_session.scroll -= sign * TOUCH_SCROLL_UNITS;
                touch_session.two_scrolled = touch_session.scrolled = 1;
            }
        }
    }
    else
    {
        int settling = touch_session.two_ended && now - touch_session.two_ended < TOUCH_LIFT_GRACE_US;
        touch_session.scroll = 0;
        if (pressed ? touch_press != TOUCH_PRESS_GAME : !touch_session.scrolled && !settling)
            touch_motion(event, now);
        else touch_rebase(event);
    }
    touch_active = 1;
    touch_id = event->touch_id;
    touch_y = event->touch_y;
}

static void on_pointer(const struct pointer_event *event, void *context)
{
    struct ps5_desktop_mouse mouse = {.header = {PS5_DESKTOP_MOUSE, sizeof(mouse)}};
    (void)context;
    switch (event->kind)
    {
    case POINTER_KEY:
    {
        struct ps5_desktop_key key = {{PS5_DESKTOP_KEY, sizeof(key)}, event->code,
                                      !!event->down, !!event->repeat};
        enqueue(&key);
        return;
    }
    case POINTER_TEXT:
        if (user >= 0) ime_start(user);
        return;
    case POINTER_MOVE:
        mouse.kind = PS5_DESKTOP_MOUSE_MOVE;
        break;
    case POINTER_BUTTON:
        mouse.kind = PS5_DESKTOP_MOUSE_BUTTON;
        switch (event->code)
        {
        case MOUSE_LEFT: mouse.button = PS5_DESKTOP_BUTTON_LEFT; break;
        case MOUSE_RIGHT: mouse.button = PS5_DESKTOP_BUTTON_RIGHT; break;
        case MOUSE_MIDDLE: mouse.button = PS5_DESKTOP_BUTTON_MIDDLE; break;
        case MOUSE_X1: mouse.button = PS5_DESKTOP_BUTTON_X1; break;
        case MOUSE_X2: mouse.button = PS5_DESKTOP_BUTTON_X2; break;
        default: return;
        }
        mouse.down = !!event->down;
        break;
    case POINTER_WHEEL:
        mouse.kind = PS5_DESKTOP_MOUSE_WHEEL;
        mouse.wheel_x = event->dx;
        mouse.wheel_y = event->dy;
        break;
    }
    if (usb_mouse) mouse.kind |= PS5_TITLE_MOUSE_RELATIVE;
    else pointer_position(&mouse.x, &mouse.y);
    enqueue(&mouse);
}

/* A one-sample drop shorter than this is controller flicker, not release. */
#define OSK_CHORD_RELEASE_US 40000

/* L3+R3 is the on-screen keyboard and Voice-to-Text chord. It acts only
 * after a stable release, so neither thumb button reaches WoW while it is held. */
static int osk_chord_update(unsigned raw, int connected, uint64_t now)
{
    int both = connected && (raw & (PAD_L3 | PAD_R3)) == (PAD_L3 | PAD_R3);
    int action = 0;

    if (!connected)
    {
        osk_chord_active = osk_chord_dropping = 0;
        return 0;
    }
    if (osk_chord_active && osk_chord_dropping &&
        now - osk_chord_drop_at >= OSK_CHORD_RELEASE_US)
    {
        action = 1;
        osk_chord_active = osk_chord_dropping = 0;
    }
    if (!both)
    {
        if (osk_chord_active && !osk_chord_dropping)
        {
            osk_chord_dropping = 1;
            osk_chord_drop_at = now;
        }
        return action;
    }
    if (!osk_chord_active) osk_chord_active = 1;
    if (osk_chord_dropping) osk_chord_dropping = 0;
    return action;
}

static unsigned gamepad_chord(unsigned raw, uint64_t now)
{
    const unsigned chord = PAD_L3 | PAD_R3;
    unsigned held = raw & chord;
    chord_swallowed &= held;
    for (unsigned i = 0; i < 2; i++)
    {
        unsigned bit = i ? PAD_R3 : PAD_L3;
        if ((held & ~chord_previous & ~chord_swallowed) & bit)
        {
            chord_pending |= bit;
            chord_at[i] = now;
        }
    }
    chord_previous = held;
    /* Delay isolated thumb clicks for 80 ms, as WoWPS5 does, so both
     * buttons of a completed shortcut are swallowed before the game sees
     * either. A short isolated click is replayed as an 80 ms tap. */
    if (held == chord)
    {
        chord_swallowed |= chord;
        chord_pending = chord_taps = 0;
    }
    for (unsigned i = 0; i < 2; i++)
    {
        unsigned bit = i ? PAD_R3 : PAD_L3;
        if (chord_pending & bit)
        {
            if (!(held & bit))
            {
                chord_pending &= ~bit;
                chord_taps |= bit;
                chord_tap_until[i] = now + 80000;
            }
            else if (now - chord_at[i] >= 80000) chord_pending &= ~bit;
        }
        if ((chord_taps & bit) && now >= chord_tap_until[i]) chord_taps &= ~bit;
    }
    return (raw & ~chord_pending & ~chord_swallowed) | chord_taps;
}

static struct voice_hold voice_hold;
static struct voice_pending voice_pending;
static uint16_t voice_typed[VOICE_TEXT_UNITS], voice_target[VOICE_TEXT_UNITS];
static unsigned voice_typed_length, voice_target_length;
static int voice_chat_open, voice_final, voice_ime, voice_dirty;
static unsigned voice_opening;
static int voice_retype;
enum voice_control { VOICE_CONTROL_NONE, VOICE_CONTROL_SEND, VOICE_CONTROL_CANCEL, VOICE_CONTROL_EDIT };
static enum voice_control voice_control;
static unsigned voice_pulses;
static uint64_t voice_pulse_at;
static const char voice_setting_path[] = "/data/forever/prefix/drive_c/wineps5-voice.txt";
static int voice_setting_rc = -1, voice_setting_logged;
static void tap_key(unsigned usage);
static void route_ime(const struct ime_edit *edit);

/* Each switch is on unless the file says exactly key=off, as the menu reads it. */
static int mouse_switch_enabled(const char *text, size_t size, const char *key)
{
    size_t begin = 0, end = 0;
    if (forever_menu_switch_span(text, size, key, &begin, &end) != 1) return 1;
    return !(end - begin == 3 && !memcmp(text + begin, "off", 3));
}

static void mouse_settings(int *invert_scroll, int *touchpad)
{
    char text[FOREVER_MENU_FILE_BYTES];
    FILE *file = fopen("/data/forever/prefix/drive_c/wineps5-mouse.txt", "r");
    size_t size;
    dualsense = *invert_scroll = *touchpad = 1;
    if (!file) return;
    size = fread(text, 1, sizeof(text), file);
    int too_large = size == sizeof(text) && fgetc(file) != EOF;
    int failed = ferror(file);
    fclose(file);
    if (too_large || failed) return;
    *invert_scroll = mouse_switch_enabled(text, size, "invert_scroll");
    dualsense = mouse_switch_enabled(text, size, "dualsense");
    *touchpad = mouse_switch_enabled(text, size, "touchpad_mouse");
}

static int voice_enabled(int *setting_rc)
{
    char text[16384];
    FILE *file = fopen(voice_setting_path, "r");
    size_t size;
    *setting_rc = file ? 0 : errno;
    if (!file) return 0;
    size = fread(text, 1, sizeof(text) - 1, file);
    int too_large = size == sizeof(text) - 1 && fgetc(file) != EOF;
    int failed = ferror(file);
    fclose(file);
    if (too_large || failed) return 0;
    text[size] = 0;
    return voice_setting_enabled(text);
}
void voice_overlay_vk_request_warmup(void);

int pw_title_voice_enabled(void)
{
    int status;
    return voice_enabled(&status);
}


static void voice_pulse(unsigned count, uint64_t now)
{
    voice_pulses = count * 2;
    voice_pulse_at = now;
}
static void vibration_tick(uint64_t now)
{
    /* During a voice pulse, keep updating the desired game state but
     * only restore it at the pulse boundary, including any intervening stop. */
    if (voice_pulses && now < voice_pulse_at) return;
    if (!voice_pulses && !dualsense) return;
    pthread_mutex_lock(&gamepad_lock);
    if (!voice_pulses && !rumble_pending)
    {
        pthread_mutex_unlock(&gamepad_lock);
        return;
    }
    int pulse = voice_pulses && !(voice_pulses & 1);
    unsigned left = pulse ? 18000 : gamepad_enabled ? vibration_left : 0;
    unsigned right = pulse ? 18000 : gamepad_enabled ? vibration_right : 0;
    rumble_pending = 0;
    /* XInput can also submit directly, so keep its writers serialized. */
    if (!dualsense) gamepad_vibration(left, right);
    pthread_mutex_unlock(&gamepad_lock);
    if (dualsense) gamepad_vibration(left, right);
    if (voice_pulses)
    {
        --voice_pulses;
        voice_pulse_at = now + 65000;
    }
}

static unsigned voice_full_text(uint16_t text[VOICE_TEXT_UNITS])
{
    unsigned length = voice_utf16(voice_prefix(voice_pending.prefix), text, 15);
    if (length) text[length++] = ' ';
    /* A shoulder press and a new transcript can land in the same tick.
     * Retype the latest body before advancing the admitted mirror. */
    memcpy(text + length, voice_target, voice_target_length * sizeof(*text));
    return length + voice_target_length;
}

static void voice_abandon(void)
{
    pw_voice_discard();
    atomic_store_explicit(&voice_overlay_recording, 0, memory_order_relaxed);
    if (voice_hold.phase == VOICE_DEFERRED) voice_hold.phase = VOICE_RECORDING;
    voice_pending_end(&voice_pending);
    voice_chat_open = voice_final = voice_ime = voice_dirty = voice_retype = 0;
    voice_opening = 0;
    voice_control = VOICE_CONTROL_NONE;
    voice_typed_length = voice_target_length = 0;
    atomic_store(&voice_queue_reset, 1);
}

static void voice_controls(unsigned buttons, int keyboard, int new_hold)
{
    struct voice_pending_result result = voice_pending_update(&voice_pending, buttons, keyboard, new_hold);
    for (unsigned i = 0; i < result.count; i++)
    {
        switch (result.actions[i])
        {
        case VOICE_SEND: voice_control = VOICE_CONTROL_SEND; break;
        case VOICE_CANCEL: voice_control = VOICE_CONTROL_CANCEL; break;
        case VOICE_EDIT: voice_control = VOICE_CONTROL_EDIT; break;
        case VOICE_ESCAPE: case VOICE_ENTER: case VOICE_PREFIX: break;
        case VOICE_RETYPE: voice_retype = 1; break;
        }
    }
}

static void voice_tick(uint64_t now)
{
    struct pw_voice_result result;
    if (pw_voice_poll(&result) && voice_chat_open)
    {
        if (result.failed || (result.final && result.muted))
        {
            voice_control = VOICE_CONTROL_CANCEL;
            voice_final = voice_dirty = voice_retype = 0;
            voice_pending_end(&voice_pending);
            pw_voice_discard();
            atomic_store_explicit(&voice_overlay_recording, 0, memory_order_relaxed);
            voice_pulse(2, now);
        }
        else
        {
            voice_target_length = voice_utf16(result.text, voice_target, VOICE_TEXT_UNITS - 8);
            voice_final = result.final;
            voice_dirty = 1;
        }
    }
    if (voice_chat_open && (voice_opening || voice_dirty || voice_retype || voice_control))
    {
        union ps5_title_input message;
        struct ps5_desktop_voice_edit *edit = (void *)&message;
        struct voice_delta delta;
        memset(edit, 0, sizeof(*edit));
        edit->flags = voice_opening;
        if (voice_control == VOICE_CONTROL_CANCEL)
            edit->flags |= PS5_DESKTOP_VOICE_ESCAPE_AFTER;
        else if (voice_retype)
        {
            if (!voice_opening)
                edit->flags |= PS5_DESKTOP_VOICE_ESCAPE_BEFORE | PS5_DESKTOP_VOICE_ENTER_BEFORE;
            edit->length = voice_full_text(edit->text);
        }
        else if (voice_dirty)
        {
            voice_text_delta(voice_typed, voice_typed_length, voice_target, voice_target_length, &delta);
            edit->erase = delta.erase;
            edit->length = delta.length;
            memcpy(edit->text, delta.text, delta.length * sizeof(*edit->text));
        }
        if (voice_control == VOICE_CONTROL_SEND) edit->flags |= PS5_DESKTOP_VOICE_ENTER_AFTER;
        edit->header = (struct ps5_desktop_header){PS5_DESKTOP_VOICE_EDIT,
            sizeof(*edit) + edit->length * sizeof(*edit->text)};
        /* Keys and UTF-16 are one posted application FIFO transaction in
         * Wine. The native hardware queue cannot reorder or evict this batch.
         * Neither the mirror nor retained controls advance on backpressure. */
        if ((edit->flags || edit->erase || edit->length) && !voice_admit(edit)) goto vibration;
        voice_opening = voice_retype = 0;
        if (voice_dirty && voice_control != VOICE_CONTROL_CANCEL)
        {
            memcpy(voice_typed, voice_target, voice_target_length * sizeof(*voice_typed));
            voice_typed_length = voice_target_length;
        }
        voice_dirty = 0;
        if (voice_control == VOICE_CONTROL_EDIT)
        {
            uint16_t full[VOICE_TEXT_UNITS];
            char text[VOICE_TEXT_BYTES];
            unsigned length = voice_full_text(full);
            voice_utf8(full, length, text, sizeof(text));
            if (user >= 0 && !ime_show_text(user, text))
            {
                voice_ime = 1;
                memcpy(voice_typed, full, length * sizeof(*full));
                memcpy(voice_target, full, length * sizeof(*full));
                voice_typed_length = voice_target_length = length;
            }
            else voice_pending.active = 1; /* Keep the selected prefix on IME failure. */
        }
        else if (voice_control == VOICE_CONTROL_SEND || voice_control == VOICE_CONTROL_CANCEL)
        {
            if (voice_control == VOICE_CONTROL_SEND)
            {
                char text[VOICE_TEXT_BYTES];
                if (voice_ime) voice_utf8(voice_target, voice_target_length, text, sizeof(text));
                voice_pending_sent(&voice_pending, voice_ime ? text : NULL);
            }
            voice_chat_open = voice_final = voice_ime = 0;
            voice_typed_length = voice_target_length = 0;
        }
        voice_control = VOICE_CONTROL_NONE;
        if (voice_final) { voice_pending_begin(&voice_pending); voice_final = 0; }
    }
vibration:
    vibration_tick(now);
}

/* WoW enables Windows' IME on its window while one of its text boxes has the
 * focus; Wine passes that on from its own thread. A box selected with the pad
 * opens the PS5 keyboard. Voice chat opens WoW's chat box itself, and nobody
 * typing on a USB keyboard wants the screen covered. */
#define TEXT_FOCUS_PRESS_US 1000000
static atomic_int text_focused;
static atomic_uint text_focus_count;
static atomic_int text_focus_managed; /* seen it switched off: not just the default */
static int keyboard_typed, text_keyboard;
static unsigned pad_previous;
static uint64_t pad_button_at;

/* source 1 is that signal. The others (2 the IME's open status, 3 its
 * position) are only logged, to show what else WoW reports. */
void pw_title_text_input(int active, int source)
{
    static atomic_uint logged[4];
    if (source < 1 || source > 3) return;
    if (atomic_fetch_add(&logged[source], 1) < 40)
        io_log("title text input source=%d active=%d", source, !!active);
    if (source != 1) return;
    if (!active) atomic_store(&text_focus_managed, 1);
    if (atomic_exchange(&text_focused, !!active) == !!active) return;
    if (active) atomic_fetch_add(&text_focus_count, 1);
}

static void text_focus_tick(uint64_t now)
{
    static unsigned handled;
    unsigned selected = atomic_load(&text_focus_count);
    if (!atomic_load(&text_focused))
    {
        if (text_keyboard && ime_is_open()) ime_show(user, 0);
        text_keyboard = 0;
    }
    else if (selected != handled && atomic_load(&text_focus_managed) && user >= 0 && !ime_is_open() && !keyboard_typed &&
             !voice_chat_open && !voice_pending.active && voice_hold.phase == VOICE_IDLE &&
             pad_button_at && now - pad_button_at <= TEXT_FOCUS_PRESS_US)
        text_keyboard = !ime_show(user, 1);
    handled = selected;
}

/* Keypad 7, 9, 1, 3 (HID usages): top left, top right, bottom left, bottom right. */
static unsigned corner_usage(void)
{
    int top = corner_y < TOUCHPAD_MID_Y, left = corner_x < TOUCHPAD_MID_X;
    return top ? (left ? 0x5f : 0x61) : (left ? 0x59 : 0x5b);
}

static void corner_key_send(unsigned usage, int down)
{
    struct ps5_desktop_key key = {{PS5_DESKTOP_KEY, sizeof(key)}, usage, !!down, 0};
    if (down) io_log("title touchpad corner key=%#x x=%u y=%u", usage, corner_x, corner_y);
    enqueue(&key);
}

/* Touchpad mouse off: the press holds its corner's key until released. */
static void corner_keys(int pressed)
{
    if (pressed && !corner_key) corner_key_send(corner_key = corner_usage(), 1);
    else if (!pressed && corner_key)
    {
        corner_key_send(corner_key, 0);
        corner_key = 0;
    }
}

static void route_pad(const struct input_event *event, uint64_t now, void *context)
{
    struct input_event pointer = *event, state = *event;
    unsigned buttons;
    if (event->code != pad_previous) pad_button_at = now;
    pad_previous = event->code;
    uint64_t released_at = osk_chord_drop_at;
    int chord_released = osk_chord_update(event->code, event->connected, now);
    int chord_down = osk_chord_active && !chord_released;
    /* Time the hold to the physical release, not the debounced one. */
    uint64_t hold_now = chord_released ? released_at :
                        osk_chord_dropping ? osk_chord_drop_at : now;
    int new_hold = chord_down && voice_hold.phase == VOICE_IDLE;
    int enabled = 0;
    if (new_hold)
    {
        enabled = voice_enabled(&voice_setting_rc);
        if (!voice_setting_logged)
        {
            io_log("voice setting path=%s rc=%d", voice_setting_path, voice_setting_rc);
            voice_setting_logged = 1;
        }
    }
    struct voice_hold_result voice = voice_hold_update(&voice_hold,
        chord_down, event->connected, 0, 0, 0, 0, hold_now, enabled);
    if (voice.ended != VOICE_IDLE)
    {
        const char *result = voice.ended == VOICE_PASSTHROUGH ? "passthrough" :
            voice.ended == VOICE_RECORDING ? "record" : "tap";
        io_log("voice hold enabled=%d result=%s held_ms=%u max_move=%u setting_rc=%d",
            voice_hold.enabled, result, (unsigned)((hold_now - voice_hold.pressed_us) / 1000),
            voice_hold_max_move(&voice_hold), voice_setting_rc);
    }
    if (voice.actions & VOICE_CAPTURE)
    {
        voice_overlay_vk_request_warmup();
        pw_voice_capture(user);
    }
    if (voice.actions & VOICE_DISCARD)
    {
        pw_voice_discard();
        atomic_store_explicit(&voice_overlay_recording, 0, memory_order_relaxed);
        if (voice_chat_open && !event->connected)
        {
            voice_pending_end(&voice_pending);
            voice_control = VOICE_CONTROL_CANCEL;
            voice_final = voice_dirty = 0;
        }
    }
    if (voice.actions & VOICE_START)
    {
        voice_pending_listen(&voice_pending);
        voice_opening = PS5_DESKTOP_VOICE_ENTER_BEFORE |
            (voice_chat_open ? PS5_DESKTOP_VOICE_ESCAPE_BEFORE : 0);
        voice_chat_open = 1;
        voice_ime = voice_final = voice_dirty = 0;
        /* Open on the last sent channel right away, before any text. */
        voice_retype = voice_pending.prefix != 0;
        voice_control = VOICE_CONTROL_NONE;
        voice_typed_length = voice_target_length = 0;
        pw_voice_start();
        if (!++voice_overlay_sequence) ++voice_overlay_sequence;
        atomic_store_explicit(&voice_overlay_recording,
            chord_down ? voice_overlay_sequence : 0, memory_order_relaxed);
        voice_pulse(1, now);
    }
    if (voice.actions & VOICE_FINISH)
    {
        atomic_store_explicit(&voice_overlay_recording, 0, memory_order_relaxed);
        pw_voice_finish();
    }
    voice_controls(event->code, 0, new_hold);
    if (!dualsense && !touchpad_mouse && event->connected && event->touches)
    {
        corner_x = event->touch_x;
        corner_y = event->touch_y;
    }
    if (chord_released && voice.ended != VOICE_RECORDING)
    {
        io_log("title pad chord action=osk");
        if (user >= 0) ime_resume(user);
    }
    buttons = gamepad_chord(event->code & ~voice_pending.swallowed, now);
    if (!event->connected)
    {
        chord_previous = chord_pending = chord_swallowed = chord_taps = 0;
        buttons = 0;
    }
    if (ime_is_open())
    {
        state = (struct input_event){.connected = state.connected};
        state.lx = state.ly = state.rx = state.ry = 128;
        buttons = 0;
    }
    if (!event->connected || !(event->code & PAD_TOUCHPAD)) touch_press = TOUCH_PRESS_NONE;
    else if (!touch_press)
        touch_press = dualsense && touchpad_mouse && event->touches >= 2 && !ime_is_open() ?
                      TOUCH_PRESS_GAME : TOUCH_PRESS_CLICK;
    gamepad_update(&state, buttons);
    if (!dualsense && !touchpad_mouse)
        corner_keys(event->connected && (event->code & PAD_TOUCHPAD) && !ime_is_open());
    /* The thumb chord is handled above for the OSK. L2's maintenance-desktop
     * Escape mapping is also excluded here: WoW receives L2 only as a game
     * trigger. Filtering a complete sample releases previously held pointer
     * buttons/keys when GetState starts polling or XInputEnable changes mode. */
    pointer.code = buttons & ~(PAD_L3 | PAD_R3 | PAD_L2);
    if (dualsense || gamepad_mode(now) || ime_is_open())
    {
        pointer.code = event->code & PAD_TOUCHPAD;
        pointer.lx = pointer.ly = pointer.rx = pointer.ry = 128;
    }
    if (!touchpad_mouse || touch_press == TOUCH_PRESS_GAME) pointer.code &= ~PAD_TOUCHPAD;
    if (touchpad_mouse) touchpad_gesture(event, now);
    else touch_active = 0;
    /* GPU touchpad motion is handled above, not the product's absolute
     * trackpad/two-finger path. Zero touches makes every press left here a left
     * click; retaining PAD_TOUCHPAD also keeps that movie-skip escape hatch
     * active while XInput owns all the other pad buttons/sticks. */
    pointer.touches = 0;
    usb_mouse = 1; /* Button transitions must not warp a relative mouse. */
    pointer_input(&pointer, on_pointer, context);
    usb_mouse = 0;
}

static void on_input(const struct input_event *event, void *context)
{
    if (event->kind == INPUT_PAD)
    {
        pad_sample = *event;
        route_pad(event, input_now_us(), context);
        return;
    }
    if (event->kind == INPUT_KEY)
    {
        keyboard_typed = 1;
        if (voice_chat_open || voice_pending.active ||
            voice_hold.phase == VOICE_DEFERRED || voice_hold.phase == VOICE_RECORDING) voice_abandon();
        else voice_controls(voice_pending.previous, 1, 0);
    }
    if (event->kind == INPUT_MOUSE_MOVE)
    {
        /* Do not clamp USB deltas: WoW camera drag needs relative raw input,
         * as WoWPS5 does. Buttons/wheels do not warp the pointer either. */
        relative_motion(event->dx, event->dy);
        return;
    }
    usb_mouse = event->kind == INPUT_MOUSE_BUTTON || event->kind == INPUT_MOUSE_WHEEL;
    pointer_input(event, on_pointer, context);
    usb_mouse = 0;
}

static void tap_key(unsigned usage)
{
    struct ps5_desktop_key key = {{PS5_DESKTOP_KEY, sizeof(key)}, usage, 1, 0};
    enqueue(&key);
    key.down = 0;
    enqueue(&key);
}

static void route_ime(const struct ime_edit *edit)
{
    union ps5_title_input message;
    struct ps5_desktop_text *text = (void *)&message;
    if (voice_ime)
    {
        char current[VOICE_TEXT_BYTES];
        ime_copy_text(current, sizeof(current));
        voice_target_length = voice_utf16(current, voice_target, VOICE_TEXT_UNITS);
        voice_dirty = 1;
        if (edit->enter) voice_control = VOICE_CONTROL_SEND;
        if (edit->cancel) { voice_control = VOICE_CONTROL_CANCEL; voice_dirty = 0; }
        return;
    }

    for (unsigned i = 0; i < edit->erase; i++) tap_key(0x2a);
    if (edit->length)
    {
        text->header = (struct ps5_desktop_header){PS5_DESKTOP_TEXT,
            sizeof(*text) + edit->length * sizeof(uint16_t)};
        text->length = edit->length;
        memcpy(text->text, edit->text, edit->length * sizeof(uint16_t));
        enqueue(text);
    }
    /* Confirmation is ordered after the final text frame so Return submits
     * the text that the user just committed. Cancellation leaves enter clear. */
    if (edit->enter) tap_key(0x28);
}

static void log_keyboard_open_diagnostics(void)
{
    for (unsigned slot = 0; slot < input_keyboard_diagnostic_count(); slot++)
    {
        struct input_keyboard_open_diagnostic opened;
        if (input_take_keyboard_open_diagnostic(slot, &opened))
            io_log("title keyboard diagnostic=open slot=%u user=%d index=%u param=%s"
                   " rc=%#x handle=%#x",
                   slot, opened.user, opened.device_index, opened.param_null ? "null" : "zero",
                   (unsigned)opened.open_rc, (unsigned)opened.handle);
    }
}

static void *poll_devices(void *unused)
{
    struct ime_edit edit;
    unsigned logged_queued = 0, logged_read = 0;
    unsigned keyboard_windows = 0;
    struct timespec log_at;
    clock_gettime(CLOCK_MONOTONIC, &log_at);
    (void)unused;
    for (;;)
    {
        struct timespec now;
        if (!pthread_mutex_trylock(&input_lock))
        {
            int x = cursor_x, y = cursor_y, changed = cursor_changed;
            cursor_changed = 0;
            pthread_mutex_unlock(&input_lock);
            if (changed) pointer_set_position(x, y);
        }
        clock_gettime(CLOCK_MONOTONIC, &now);
        input_poll(on_input, NULL);
        log_keyboard_open_diagnostics();
        {
            unsigned index, length;
            if (input_take_keyboard_activity(&index, &length))
                io_log("title keyboard state connected=1 active_keys>=1 index=%u length=%u",
                       index, length);
        }
        /* Expire the XInput lease, pending isolated thumb clicks, and the
         * OSK release debounce even when scePadRead has no new records. */
        route_pad(&pad_sample, input_now_us(), NULL);
        pointer_frame((uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000, on_pointer, NULL);
        /* One coalesced hardware-plane update per input/display tick, after
         * pointer_frame has applied the latest relative or absolute motion. */
        cursor_update((uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000);
        if (now.tv_sec - log_at.tv_sec >= 10)
        {
            unsigned queued = atomic_load(&stat_queued), read = atomic_load(&stat_read);
            if (queued != logged_queued || read != logged_read)
                io_log("title input window_s=10 queued=%u read=%u resets=%u",
                       queued - logged_queued, read - logged_read, atomic_exchange(&stat_resets, 0));
            {
                unsigned multi, reordered;
                input_take_pad_order_stats(&multi, &reordered);
                if (multi)
                    io_log("title pad records window_s=10 multi=%u reordered=%u", multi, reordered);
            }
            if (touch_rest.span)
                io_log("title touch rest window_s=10 span=%d", touch_rest.span);
            touch_rest.span = 0;
            for (unsigned slot = 0; slot < input_keyboard_diagnostic_count(); slot++)
            {
                struct input_keyboard_diagnostics diagnostic;
                if (!input_take_keyboard_diagnostics(slot, &diagnostic)) continue;
                io_log("title keyboard diagnostic=state slot=%u user=%d index=%u param=%s"
                       " handle=%#x window_s=10 privilege=%s calls=%llu rc_nonzero=%llu"
                       " last_rc=%#x connected=%llu byte8_nonzero=%llu last_byte8=%#x"
                       " length_nonzero=%llu max_length=%u usage_nonzero=%llu",
                       slot, diagnostic.user, diagnostic.device_index,
                       diagnostic.param_null ? "null" : "zero", (unsigned)diagnostic.handle,
                       keyboard_windows ? "post" : "pre",
                       (unsigned long long)diagnostic.reads,
                       (unsigned long long)diagnostic.rc_nonzero, (unsigned)diagnostic.last_rc,
                       (unsigned long long)diagnostic.connected,
                       (unsigned long long)diagnostic.byte8_nonzero, diagnostic.last_byte8,
                       (unsigned long long)diagnostic.length_nonzero, diagnostic.max_length,
                       (unsigned long long)diagnostic.usage_nonzero);
                io_log("title keyboard diagnostic=read slot=%u user=%d index=%u param=%s"
                       " handle=%#x window_s=10 privilege=%s calls=%llu errors=%llu"
                       " last_rc=%#x records=%llu connected=%llu usage_nonzero=%llu",
                       slot, diagnostic.user, diagnostic.device_index,
                       diagnostic.param_null ? "null" : "zero", (unsigned)diagnostic.handle,
                       keyboard_windows ? "post" : "pre",
                       (unsigned long long)diagnostic.queue_reads,
                       (unsigned long long)diagnostic.queue_errors,
                       (unsigned)diagnostic.last_queue_rc,
                       (unsigned long long)diagnostic.queue_records,
                       (unsigned long long)diagnostic.queue_connected,
                       (unsigned long long)diagnostic.queue_usage_nonzero);
            }
            keyboard_windows++;
            if (keyboard_windows == 1)
            {
                int privilege = input_keyboard_set_process_privilege();
                io_log("title keyboard diagnostic=privilege nid=K1A7IJp5xYc arg=1"
                       " rc=%#x boundary=after_pre_window", (unsigned)privilege);
                io_log("title keyboard diagnostic=focus nid=jqRcNtZmLuE"
                       " action=skipped_unknown_pointer_abi");
            }
            else if (keyboard_windows == 6)
            {
                input_keyboard_request_zero_param_phase();
                io_log("title keyboard diagnostic=param_switch from=null to=zero"
                       " boundary=after_window_6 tester=repeat_A_Shift_Return");
            }
            logged_queued = queued;
            logged_read = read;
            log_at = now;
        }
        if (ime_poll(&edit)) route_ime(&edit);
        voice_tick(input_now_us());
        text_focus_tick(input_now_us());
        usleep(4000);
    }
    return NULL;
}

int pw_title_input_start(void)
{
    pthread_t thread;
    int status;
    user = input_open(&status);
    /* Voice, XInput and USB DualSense output all use two-motor rumble.
     * The pad can open in audio haptics mode and ignore those commands. */
    int pad = input_pad_handle();
    if (pad >= 0)
    {
        int rc = scePadSetVibrationMode(pad, PAD_VIBRATION_COMPATIBLE);
        io_log("title pad compatible rumble rc=%#x", (unsigned)rc);
    }
    io_log("input user=%d status=%#x %s", user, status, input_describe());
    pointer_init(PS5_DESKTOP_WIDTH, PS5_DESKTOP_HEIGHT);
    pointer_options_escape(1);
    int invert_scroll;
    mouse_settings(&invert_scroll, &touchpad_mouse);
    if (dualsense && pad >= 0)
        io_log("title DualSense motion result=%d", scePadSetMotionSensorState(pad, 1));
    pointer_set_invert_scroll(invert_scroll);
    io_log("title touchpad mouse=%s", touchpad_mouse ? "on" : "off");
    if ((status = cursor_allocate())) return status;
    status = pthread_create(&thread, NULL, poll_devices, NULL);
    if (!status) pthread_detach(thread);
    return status;
}

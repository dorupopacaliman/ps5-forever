/* As WoWPS5 does, read devices on a 4 ms native worker and send hardware
 * input only from a Wine message-pump thread. No compositor is linked here. */
#include <stdio.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdlib.h>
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

/* What WoW reads from the pad and wants from its motors. Never held during
 * queue or Wine calls. */
static pthread_mutex_t gamepad_lock = PTHREAD_MUTEX_INITIALIZER;
static int gamepad_connected;
static unsigned vibration_left, vibration_right;
static int rumble_pending;
/* The PS5 can ignore a motor command, or refuse one, around the time its
 * keyboard or menu has the pad. Wine sends each change once, so for two seconds
 * after the pad is back, or after a refusal, the latest state is sent again. */
#define RUMBLE_AGAIN_US 2000000
#define RUMBLE_AGAIN_EVERY_US 100000
static uint64_t rumble_changed_at, rumble_again_at, rumble_again_until;
static int rumble_refused, rumble_taken, rumble_while_taken;
/* Winebus reads the pad 125 times a second. Once it stops, nobody is left to
 * stop the motors or release the triggers. */
#define PAD_ABANDONED_US 2000000
static uint64_t pad_polled_at, triggers_off_at;
static unsigned triggers_off_tries;
/* The game's last light bar color and trigger effects: a pad that comes back
 * has neither, nor rumble mode and motion. Under gamepad_lock. */
static uint8_t light_color[4], light_set;
/* The pad set up last, and when a refused setup is tried again. */
static int setup_handle = -1, setup_due;
static uint64_t setup_at;
static unsigned setup_tries;
static struct input_event pad_sample = {.kind = INPUT_PAD, .lx = 128, .ly = 128, .rx = 128, .ry = 128};
static unsigned chord_previous, chord_pending, chord_swallowed, chord_taps;
static uint64_t chord_at[2], chord_tap_until[2];
static int osk_chord_active, osk_chord_dropping;
static uint64_t osk_chord_drop_at;
static int touch_active;
static uint8_t touch_id;
static uint16_t touch_y;
/* Menu "Touchpad mouse in WoW". Off leaves the touchpad to WoW and add-ons:
 * they get both contacts and every press, and the mouse none of it. */
static int touchpad_mouse = 1;
static uint8_t usb_input[64] = {1, 128, 128, 128, 128, 0, 0, 0, 8, [33] = 128, [37] = 128};
static uint32_t usb_sequence;
/* The report's sensor clock (1/3 us). SDL takes a step back for a wrap of the
 * counter and jumps 24 minutes ahead, so it only ever goes forward. */
static uint32_t usb_clock;
static uint64_t usb_clock_at;

/* With the touchpad mouse on, a two-finger press is WoW's
 * own touchpad button (PADBACK, its Focus UI), decided as it goes down. The
 * PS5 keeps Create to itself. */
static atomic_int touch_game;

/* The last pad button pressed, and when any last changed. */
static unsigned pad_previous;
static atomic_uint pad_pressed;
static _Atomic uint64_t pad_changed_at;

/* Wine offers the virtual DualSense when this is there. */
int pw_dualsense_enabled(void) { return 1; }

int scePadSetVibration(int handle, const void *motors);
int scePadSetVibrationMode(int handle, int mode);
enum { PAD_VIBRATION_COMPATIBLE = 2 };

static uint64_t input_now_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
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
    p[10] = (!touchpad_mouse || touch_game) && (buttons & PAD_TOUCHPAD) ? 2 : 0;
    for (unsigned i = 0; i < 3; i++)
    {
        pack_sensor(p + 16 + 2*i, s->angular_velocity[i] * (16.f * 57.29578f));
        pack_sensor(p + 22 + 2*i, s->acceleration[i] * 8192.f);
    }
    if (s->pad_timestamp)
    {
        if (s->pad_timestamp > usb_clock_at)
            usb_clock += (uint32_t)(s->pad_timestamp - usb_clock_at) * 3u;
        usb_clock_at = s->pad_timestamp;
    }
    memcpy(p + 28, &usb_clock, sizeof(usb_clock)); /* both targets little endian */
    pack_contact(p + 33, !touchpad_mouse && s->touches >= 1, s->touch_id, s->touch_x, s->touch_y);
    pack_contact(p + 37, !touchpad_mouse && s->touches == 2, s->touch2_id, s->touch2_x, s->touch2_y);
}

static void gamepad_update(const struct input_event *sample, unsigned buttons)
{
    pthread_mutex_lock(&gamepad_lock);
    if (!sample->connected)
    {
        /* It may only be unreadable: tell the motors too. */
        if (gamepad_connected)
            rumble_pending |= vibration_left || vibration_right || rumble_refused;
        vibration_left = vibration_right = 0;
        setup_handle = -1; /* set up again when it is back */
        setup_due = 0;
    }
    pack_dualsense(sample, buttons);
    gamepad_connected = sample->connected;
    pthread_mutex_unlock(&gamepad_lock);
}

/* WoW has the DualSense, so XInput has no controller. Wine still needs these
 * three: without them its XInput looks for controllers by itself. */
unsigned pw_title_get_gamepad(unsigned index, struct wine_ps5_gamepad_state *out, int poll)
{
    (void)poll;
    return index >= 4 || !out ? 160 : 1167; /* bad arguments, not connected */
}

unsigned pw_title_set_gamepad_vibration(unsigned index, unsigned left, unsigned right)
{
    return index >= 4 || left > 65535 || right > 65535 ? 160 : 1167;
}

void pw_title_enable_gamepad(int enabled) { (void)enabled; }

/* Only the input thread submits rumble. Bound diagnostics. */
static int gamepad_vibration(unsigned left, unsigned right)
{
    static unsigned logged, errors;
    uint8_t motors[2] = {left >> 8, right >> 8};
    int handle = input_pad_handle();
    if (handle < 0) return handle;
    int rc = scePadSetVibration(handle, motors);
    if (logged < 12 || (rc < 0 && errors < 4))
    {
        logged++;
        if (rc < 0) errors++;
        io_log("title pad rumble left=%u right=%u rc=%#x",
               (unsigned)motors[0], (unsigned)motors[1], (unsigned)rc);
    }
    return rc;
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

static struct trigger_effect trigger_state;

/* The first results, and later refusals. Under gamepad_lock. */
static void send_light(void)
{
    static unsigned logged, errors;
    int rc = scePadSetLightBar(input_pad_handle(), light_color);
    if (logged < 4 || (rc < 0 && errors < 4))
    {
        logged++;
        if (rc < 0) errors++;
        io_log("title pad light=%02x%02x%02x rc=%#x", light_color[0], light_color[1],
               light_color[2], (unsigned)rc);
    }
}

static int send_triggers(const struct trigger_effect *effect)
{
    static unsigned logged, errors;
    int rc = scePadSetTriggerEffect(input_pad_handle(), effect);
    if (logged < 4 || (rc < 0 && errors < 4))
    {
        logged++;
        if (rc < 0) errors++;
        io_log("title pad triggers mask=%u modes=%u,%u rc=%#x", effect->mask,
               effect->side[0].mode, effect->side[1].mode, (unsigned)rc);
    }
    return rc;
}

/* Voice and USB DualSense output all use two-motor rumble. The pad can open in
 * audio haptics mode and ignore those commands. */
static int pad_setup(int handle)
{
    int mode = scePadSetVibrationMode(handle, PAD_VIBRATION_COMPATIBLE);
    int motion = scePadSetMotionSensorState(handle, 1);
    io_log("title pad compatible rumble rc=%#x", (unsigned)mode);
    io_log("title DualSense motion result=%d", motion);
    setup_handle = handle;
    return mode < 0 || motion < 0;
}

/* On the input thread. Sets up a pad that was opened again or came back. */
static void pad_setup_tick(uint64_t now)
{
    int handle = input_pad_handle();
    pthread_mutex_lock(&gamepad_lock);
    int connected = gamepad_connected;
    pthread_mutex_unlock(&gamepad_lock);
    if (handle < 0 || !connected) return;
    if (handle != setup_handle && !setup_due)
    {
        setup_due = 1;
        setup_at = now;
        setup_tries = 0;
    }
    if (!setup_due || now < setup_at) return;
    /* A pad that refuses one of them still plays: a few tries, then as it is. */
    setup_due = pad_setup(handle) && ++setup_tries < 5;
    setup_at = now + 500000;
    pthread_mutex_lock(&gamepad_lock);
    if (light_set) send_light();
    if (trigger_state.mask) send_triggers(&trigger_state);
    rumble_again_until = now + RUMBLE_AGAIN_US;
    pthread_mutex_unlock(&gamepad_lock);
}

/* Called on the parent's native service thread. Never wait for IPC while
 * holding gamepad_lock. Input stays neutral during a disconnect. */
int pw_pad_exchange(uint8_t *input, const uint8_t *output)
{
    if (!!input == !!output || (output && output[0] != 2)) return -1;
    pthread_mutex_lock(&gamepad_lock);
    if (input)
    {
        pad_polled_at = input_now_us();
        memcpy(input, usb_input, 64);
        input[7] = ++usb_sequence;
        memcpy(input + 12, &usb_sequence, sizeof(usb_sequence));
    }
    else
    {
        /* SDL sends the full rumble state on each USB effects report.
         * Clearing both emulation bits is a stop, even without bit 1.
         * Apply on the pad thread so voice and HID have one motor writer. */
        int rumble = (output[1] & 1) || (output[39] & 4);
        unsigned left = rumble ? output[4] * 257u : 0;
        unsigned right = rumble ? output[3] * 257u : 0;
        if (gamepad_connected && (left != vibration_left || right != vibration_right || rumble))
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
            for (unsigned i = 0; i < 2; i++)
                if (effect.mask & (1u << i)) trigger_state.side[i] = effect.side[i];
            trigger_state.mask |= effect.mask;
            triggers_off_tries = 0;
            if (gamepad_connected) send_triggers(&effect);
        }
        if (output[2] & 4)
        {
            memcpy(light_color, output + 45, 3);
            light_set = 1;
            if (gamepad_connected) send_light();
        }
    }
    pthread_mutex_unlock(&gamepad_lock);
    return 0;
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

/* The cursor sometimes jumps, mostly to the middle of the screen. Log every
 * move that the last event given to Wine doesn't explain. */
#define CURSOR_JUMP 48
static int cursor_sent;

int pw_title_read_input(union ps5_title_input *out, unsigned capacity,
                        int x, int y, int width, int height)
{
    int result = 0, jumped = 0, from_x, from_y;
    static unsigned logged;
    if (capacity < sizeof(*out)) return 0;
    pthread_mutex_lock(&input_lock);
    from_x = cursor_x;
    from_y = cursor_y;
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
            jumped = abs(next_x - from_x) + abs(next_y - from_y) > CURSOR_JUMP + cursor_sent;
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
    cursor_sent = 0;
    if (result && out->header.type == PS5_DESKTOP_MOUSE)
    {
        /* Wine may accelerate relative moves, up to four times. */
        if (out->mouse.kind == PS5_DESKTOP_MOUSE_MOVE) cursor_sent = PS5_DESKTOP_WIDTH + PS5_DESKTOP_HEIGHT;
        else if (out->mouse.kind == (PS5_DESKTOP_MOUSE_MOVE | PS5_TITLE_MOUSE_RELATIVE))
            cursor_sent = 4 * (abs(out->mouse.x) + abs(out->mouse.y));
    }
    x = cursor_x;
    y = cursor_y;
    pthread_mutex_unlock(&input_lock);
    if (jumped && logged < 500)
    {
        logged++;
        io_log("title cursor jumped from=%d,%d to=%d,%d pressed=%#x two_finger=%d since_ms=%u",
               from_x, from_y, x, y, atomic_load(&pad_pressed), atomic_load(&touch_game),
               (unsigned)((input_now_us() - atomic_load(&pad_changed_at)) / 1000));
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

/* The cursor follows the finger once it has moved past some slack, separately
 * across and down, so the wobble of a resting finger (within about 0.25 mm)
 * moves nothing. A press rolls the fingertip further: it gets more slack, as
 * does the moment after its release, until the finger leaves it. */
#define TOUCH_REST_SLACK 8
#define TOUCH_PRESS_SLACK 20
#define TOUCH_RELEASE_HOLD_US 60000
static struct
{
    int x, y;
    int pressed, held;
    uint64_t until; /* 0: held until the finger leaves the slack */
} touch_follow;

static void touch_rebase(const struct input_event *event)
{
    touch_follow.x = event->touch_x;
    touch_follow.y = event->touch_y;
}

static void touch_press_edges(const struct input_event *event, int pressed, uint64_t now)
{
    if (pressed == touch_follow.pressed) return;
    touch_follow.pressed = pressed;
    touch_follow.held = 1;
    touch_follow.until = pressed ? 0 : now + TOUCH_RELEASE_HOLD_US;
    touch_rebase(event);
}

static int touch_past(int distance, int slack)
{
    return distance > slack ? distance - slack : distance < -slack ? distance + slack : 0;
}

/* Two cursor pixels per touch unit. */
static void touch_motion(const struct input_event *event, uint64_t now)
{
    int x, y, dx, dy, slack;
    if (touch_follow.until && now >= touch_follow.until)
    {
        touch_follow.held = touch_follow.until = 0;
        touch_rebase(event);
    }
    slack = touch_follow.held ? TOUCH_PRESS_SLACK : TOUCH_REST_SLACK;
    x = event->touch_x - touch_follow.x;
    y = event->touch_y - touch_follow.y;
    dx = touch_past(x, slack);
    dy = touch_past(y, slack);
    if (!dx && !dy) return;
    touch_follow.held = touch_follow.until = 0;
    touch_follow.x += touch_past(x, TOUCH_REST_SLACK);
    touch_follow.y += touch_past(y, TOUCH_REST_SLACK);
    relative_motion(dx * 2, dy * 2);
}

static void touchpad_gesture(const struct input_event *event, uint64_t now)
{
    unsigned touches = event->connected ? event->touches : 0;
    int pressed = event->connected && (event->code & PAD_TOUCHPAD);
    int same, dy = 0;
    /* The switch can close before the contact arrives, or outlast it: a new or
     * replaced finger rebases below and keeps any hold. */
    touch_press_edges(event, pressed, now);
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
        if (pressed && !touch_game) touch_motion(event, now);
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
        if (pressed ? !touch_game : !touch_session.scrolled && !settling)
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
/* WoW's text box, as Wine reports it (pw_title_text_input). */
static atomic_int text_focused;
static atomic_int text_focus_managed; /* seen it switched off: not just the default */
static _Atomic uint64_t text_focus_at;
/* Speaking into a text box the player had already selected, such as a whisper:
 * when it was selected, or 0 when voice opened the chat. That box keeps its own
 * channel, not the last sent one, until L1 or R1 opens the chat anew. */
static uint64_t voice_box_at;

/* Enter or Cross in a text box sends without voice: the next recording opens
 * the chat where WoW itself left it. */
static void text_box_sent(void)
{
    if (atomic_load(&text_focused) && atomic_load(&text_focus_managed) && !voice_chat_open)
        voice_pending_sent(&voice_pending, "");
}

enum voice_control { VOICE_CONTROL_NONE, VOICE_CONTROL_SEND, VOICE_CONTROL_CANCEL,
                     VOICE_CONTROL_ERASE, VOICE_CONTROL_EDIT };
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
    *invert_scroll = *touchpad = 1;
    if (!file) return;
    size = fread(text, 1, sizeof(text), file);
    int too_large = size == sizeof(text) && fgetc(file) != EOF;
    int failed = ferror(file);
    fclose(file);
    if (too_large || failed) return;
    *invert_scroll = mouse_switch_enabled(text, size, "invert_scroll");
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
    pthread_mutex_lock(&gamepad_lock);
    if (pad_polled_at && now > pad_polled_at + PAD_ABANDONED_US)
    {
        pad_polled_at = 0;
        rumble_pending |= vibration_left || vibration_right || rumble_refused;
        vibration_left = vibration_right = 0;
        /* Kept as off, so a pad that is away gets it when it is back. */
        trigger_state = (struct trigger_effect){.mask = trigger_state.mask};
        triggers_off_tries = trigger_state.mask ? 5 : 0;
        triggers_off_at = now;
    }
    if (triggers_off_tries && gamepad_connected && now >= triggers_off_at)
    {
        triggers_off_tries = send_triggers(&trigger_state) < 0 ? triggers_off_tries - 1 : 0;
        triggers_off_at = now + 500000;
    }
    int again = !voice_pulses && !rumble_pending && gamepad_connected && !rumble_taken &&
                now < rumble_again_until && now >= rumble_again_at &&
                (vibration_left || vibration_right || rumble_refused ||
                 now - rumble_changed_at < RUMBLE_AGAIN_US);
    if (!voice_pulses && !rumble_pending && !again)
    {
        pthread_mutex_unlock(&gamepad_lock);
        return;
    }
    int pulse = voice_pulses && !(voice_pulses & 1);
    unsigned left = pulse ? 18000 : vibration_left;
    unsigned right = pulse ? 18000 : vibration_right;
    rumble_pending = 0;
    pthread_mutex_unlock(&gamepad_lock);
    if (!again) rumble_changed_at = now;
    if (rumble_taken) rumble_while_taken = 1;
    rumble_again_at = now + RUMBLE_AGAIN_EVERY_US;
    rumble_refused = gamepad_vibration(left, right) < 0;
    if (rumble_refused && !again) rumble_again_until = now + RUMBLE_AGAIN_US;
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

/* The box the player selected is still there, with only our text to erase. */
static int voice_box_same(void)
{
    return voice_box_at && !voice_pending.prefix && atomic_load(&text_focused) &&
           atomic_load(&text_focus_at) == voice_box_at;
}

/* Not the player's choice, unlike Circle: their own box stays open. */
static void voice_fail(void)
{
    int keep = voice_box_at && !voice_pending.prefix;
    voice_pending_end(&voice_pending);
    voice_control = keep ? VOICE_CONTROL_ERASE : VOICE_CONTROL_CANCEL;
    voice_final = voice_retype = 0;
    voice_dirty = keep;
    voice_target_length = 0;
}

static void voice_tick(uint64_t now)
{
    struct pw_voice_result result;
    if (pw_voice_poll(&result) && voice_chat_open)
    {
        if (result.failed || (result.final && result.muted))
        {
            voice_fail();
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
    /* The player went on to another box: nothing of ours to erase there. */
    if (voice_control == VOICE_CONTROL_ERASE && !voice_box_same()) voice_typed_length = 0;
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
        else if (voice_control != VOICE_CONTROL_NONE)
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

static int cursor_on_right(void)
{
    int x;
    pthread_mutex_lock(&input_lock);
    x = cursor_x;
    pthread_mutex_unlock(&input_lock);
    return x >= PS5_DESKTOP_WIDTH / 2;
}

/* WoW enables Windows' IME on its window while one of its text boxes has the
 * focus; Wine passes that on from its own thread. Three presses select a box on
 * purpose, and each opens the PS5 keyboard once: a click, WoW's chat buttons
 * (L1 + R1 + down) and Focus UI. WoW also selects the chat box again by itself,
 * after a chat tab, the channel list or the tab settings: that opens nothing.
 * Voice chat opens WoW's chat box itself, and nobody typing on a USB keyboard
 * wants the screen covered. WoW also enables it as it exits, which Wine reports
 * as off, and for an instant as it logs in. */
#define TEXT_FOCUS_PRESS_US 1000000
#define TEXT_FOCUS_SETTLE_US 100000
static int keyboard_typed, text_keyboard;
enum text_press { TEXT_PRESS_NONE, TEXT_PRESS_CLICK, TEXT_PRESS_CHAT, TEXT_PRESS_FOCUS };
static enum text_press text_press;
static uint64_t text_press_at;
static int text_press_left;     /* where the keyboard goes for that press */
static int text_box_left = -1;  /* where it last went; -1 not yet */

/* Every new press replaces the one before. A click is on the box, so the
 * keyboard goes to the other side. The cursor says nothing about the other two:
 * WoW's chat is on the left and its bags, with their search box, on the right. */
static void text_press_note(enum text_press press, uint64_t now)
{
    text_press = press;
    text_press_at = now;
    text_press_left = press == TEXT_PRESS_CLICK ? cursor_on_right() : press == TEXT_PRESS_FOCUS;
}

/* L3 + R3: where it was for the selected box, or away from the cursor. */
static int keyboard_open(void)
{
    int left = atomic_load(&text_focused) && text_box_left >= 0 ? text_box_left : cursor_on_right();
    return ime_resume(user, left);
}

/* source 1 is that signal. The others (2 the IME's open status, 3 its
 * position) are only logged, to show what else WoW reports. */
void pw_title_text_input(int active, int source)
{
    static atomic_uint logged[4];
    if (source < 1 || source > 3) return;
    if (atomic_fetch_add(&logged[source], 1) < 500)
        io_log("title text input source=%d active=%d", source, !!active);
    if (source != 1) return;
    if (!active) atomic_store(&text_focus_managed, 1);
    else if (!atomic_load(&text_focused)) atomic_store(&text_focus_at, input_now_us());
    atomic_store(&text_focused, !!active);
}

static void text_focus_tick(uint64_t now)
{
    static uint64_t handled;
    /* In the order opposite to pw_title_text_input's. */
    int focused = atomic_load(&text_focused);
    uint64_t selected = atomic_load(&text_focus_at);
    /* Once the player closes it, one opened with L3 + R3 is not ours. */
    if (!ime_is_open()) text_keyboard = 0;
    if (!focused)
    {
        if (text_keyboard) ime_show(user, 0);
        text_keyboard = 0;
        return;
    }
    if (selected == handled || now < selected + TEXT_FOCUS_SETTLE_US) return;
    handled = selected;
    enum text_press press = selected >= text_press_at ? text_press : TEXT_PRESS_NONE;
    if (press) text_press = TEXT_PRESS_NONE;
    if (press && atomic_load(&text_focus_managed) && user >= 0 && !ime_is_open() && !keyboard_typed &&
        !voice_chat_open && !voice_pending.active && voice_hold.phase == VOICE_IDLE &&
        selected <= text_press_at + TEXT_FOCUS_PRESS_US)
    {
        text_box_left = text_press_left;
        text_keyboard = !ime_resume(user, text_box_left);
        io_log("title keyboard auto press=%d left=%d", press, text_box_left);
    }
}

#define KEYBOARD_CLOSE_US 300000
static uint64_t keyboard_seen;
static int keyboard_closing;

static void route_pad(const struct input_event *event, uint64_t now, void *context)
{
    struct input_event pointer = *event, state = *event;
    unsigned buttons, code = event->connected ? event->code : 0, pressed = code & ~pad_previous;
    if (code != pad_previous) pad_changed_at = now;
    if (pressed) pad_pressed = pressed;
    if (pressed & PAD_TOUCHPAD)
        touch_game = touchpad_mouse && event->touches >= 2 && !ime_is_open();
    pad_previous = code;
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
        if (voice_chat_open && !event->connected) voice_fail();
    }
    if (voice.actions & VOICE_START)
    {
        /* Recording again over an unsent text stays in the player's box, and
         * erases only that text. */
        int again = voice_chat_open && voice_box_same();
        int in_box = atomic_load(&text_focused) && atomic_load(&text_focus_managed) &&
                     (!voice_chat_open || (voice_box_at && !voice_pending.prefix));
        voice_box_at = in_box ? atomic_load(&text_focus_at) : 0;
        voice_pending_listen(&voice_pending, in_box);
        voice_opening = in_box ? 0 : PS5_DESKTOP_VOICE_ENTER_BEFORE |
            (voice_chat_open ? PS5_DESKTOP_VOICE_ESCAPE_BEFORE : 0);
        if (!again) voice_typed_length = 0;
        voice_target_length = 0;
        voice_dirty = voice_typed_length != 0;
        voice_chat_open = 1;
        voice_ime = voice_final = 0;
        /* Open on the last sent channel right away, before any text. */
        voice_retype = voice_pending.prefix != 0;
        voice_control = VOICE_CONTROL_NONE;
        io_log("voice chat box=%s channel=%s", in_box ? "selected" : "new",
               voice_prefix(voice_pending.prefix));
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
    if (chord_released && voice.ended != VOICE_RECORDING)
    {
        io_log("title pad chord action=osk");
        if (user >= 0) keyboard_open();
    }
    buttons = gamepad_chord(event->code & ~voice_pending.swallowed, now);
    if (!event->connected)
    {
        chord_previous = chord_pending = chord_swallowed = chord_taps = 0;
        buttons = 0;
    }
    /* The press that closes the keyboard is not for WoW: Circle would leave
     * the chat. The PS5 can hand the controller back before its release. */
    if (ime_is_open()) keyboard_seen = now;
    int taken = event->connected && (ime_is_open() || event->intercepted);
    if (rumble_taken && !taken)
    {
        rumble_again_until = now + RUMBLE_AGAIN_US;
        /* Ignored without a word, however long ago: also a stop. */
        if (rumble_while_taken) rumble_changed_at = now;
        rumble_while_taken = 0;
    }
    rumble_taken = taken;
    keyboard_closing = (code & (PAD_CIRCLE | PAD_R2)) &&
                       (keyboard_closing || now - keyboard_seen < KEYBOARD_CLOSE_US);
    if (ime_is_open() || keyboard_closing)
    {
        state = (struct input_event){.connected = state.connected, .pad_timestamp = state.pad_timestamp};
        state.lx = state.ly = state.rx = state.ry = 128;
        buttons = 0;
    }
    /* Before WoW gets it: sending can take the focus away at once. */
    if (pressed & buttons & PAD_CROSS) text_box_sent();
    gamepad_update(&state, buttons);
    /* WoW gets the pad itself; only the touchpad button is a mouse button. */
    pointer.code = event->code & PAD_TOUCHPAD;
    pointer.lx = pointer.ly = pointer.rx = pointer.ry = 128;
    if (!touchpad_mouse || touch_game) pointer.code &= ~PAD_TOUCHPAD;
    /* What WoW doesn't get selects nothing. */
    if (!event->connected || ime_is_open() || keyboard_closing) text_press = TEXT_PRESS_NONE;
    else if (pressed)
    {
        const unsigned chat = PAD_L1 | PAD_R1 | PAD_DOWN;
        text_press_note(pressed & pointer.code & PAD_TOUCHPAD ? TEXT_PRESS_CLICK :
                        (pressed & PAD_TOUCHPAD) ? TEXT_PRESS_FOCUS :
                        (pressed & PAD_DOWN) && (code & chat) == chat ? TEXT_PRESS_CHAT :
                        TEXT_PRESS_NONE, now);
    }
    if (touchpad_mouse) touchpad_gesture(event, now);
    else touch_active = 0;
    /* GPU touchpad motion is handled above, not the product's absolute
     * trackpad/two-finger path. Zero touches makes every press left here a left
     * click; retaining PAD_TOUCHPAD also keeps that movie-skip escape hatch
     * active while WoW owns all the other pad buttons/sticks. */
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
    if (event->kind == INPUT_KEY || event->kind == INPUT_MOUSE_BUTTON) text_press = TEXT_PRESS_NONE;
    if (event->kind == INPUT_KEY)
    {
        keyboard_typed = 1;
        if (voice_chat_open || voice_pending.active ||
            voice_hold.phase == VOICE_DEFERRED || voice_hold.phase == VOICE_RECORDING) voice_abandon();
        else voice_controls(voice_pending.previous, 1, 0);
        if (event->down && (event->code == 0x28 || event->code == 0x58)) text_box_sent();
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

    if (edit->cancel)
    {
        /* One batch: a long message would overflow the key queue. */
        struct ps5_desktop_voice_edit back = {.header = {PS5_DESKTOP_VOICE_EDIT, sizeof(back)}, .erase = edit->erase};
        for (unsigned tries = 0; back.erase && !voice_admit(&back) && tries < 20; tries++) usleep(100);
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
     * the text that the user just committed. */
    if (edit->enter)
    {
        voice_pending_sent(&voice_pending, "");
        tap_key(0x28);
    }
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
        {
            static unsigned logged;
            int error;
            if (input_take_pad_error(&error) && logged++ < 16)
                io_log("title pad unreadable handle=%#x error=%#x", (unsigned)input_pad_handle(),
                       (unsigned)error);
        }
        log_keyboard_open_diagnostics();
        {
            unsigned index, length;
            if (input_take_keyboard_activity(&index, &length))
                io_log("title keyboard state connected=1 active_keys>=1 index=%u length=%u",
                       index, length);
        }
        /* Expire pending isolated thumb clicks, and the
         * OSK release debounce even when scePadRead has no new records. */
        route_pad(&pad_sample, input_now_us(), NULL);
        pad_setup_tick(input_now_us());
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
    int pad = input_pad_handle();
    if (pad >= 0)
    {
        setup_due = pad_setup(pad);
        setup_at = input_now_us() + 500000;
        setup_tries = 1;
    }
    io_log("input user=%d status=%#x %s", user, status, input_describe());
    pointer_init(PS5_DESKTOP_WIDTH, PS5_DESKTOP_HEIGHT);
    pointer_options_escape(1);
    int invert_scroll;
    mouse_settings(&invert_scroll, &touchpad_mouse);
    pointer_set_invert_scroll(invert_scroll);
    io_log("title touchpad mouse=%s", touchpad_mouse ? "on" : "off");
    if ((status = cursor_allocate())) return status;
    status = pthread_create(&thread, NULL, poll_devices, NULL);
    if (!status) pthread_detach(thread);
    return status;
}

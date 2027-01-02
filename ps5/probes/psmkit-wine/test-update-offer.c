/* The update question that comes by itself, with the launcher's own input code
 * (title/main.c, pointer.c) and menu: only a press that is meant for it may answer it. */
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../title/forever-menu.h"
#include "../../title/input.h"
#include "../../title/pointer.h"

#define PS5_TITLE_EMBEDDED 1

static pthread_mutex_t message_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct forever_menu_state menu;
static int input_draining, pending_update_offer, pad_unknown = 1, physical_stick, pad_event;
static uint64_t input_ready_at, clock_us = 1000000;
static uint8_t physical_keys[256];
static uint32_t physical_pad, physical_mouse, menu_pad;
static enum forever_menu_command menu_ime_command, last;
static int forwarded, clicks, ime_open, game_starting, opened;
/* The automatic start of WoW: when it is due, and what came of it. */
#define AUTOSTART_COUNTDOWN_US 5000000ull
static uint64_t autostart_at;
static int autostart_client, autostart_l1, wow_ready, wow_started, wow_canceled, wow_refused, tabs;
static char hint[64];
static void compositor_hint_start(const char *text, uint64_t now) { (void)now; snprintf(hint, sizeof(hint), "%s", text); }
static void compositor_hint_stop(void) { hint[0] = 0; }
int forever_title_autostart_ready(void) { return wow_started || wow_canceled ? 0 : wow_ready; }
static void forever_title_autostart_cancel(const char *why) { assert(!strcmp(why, "L1")); wow_canceled++; }
static const char *forever_title_autostart_name(void) { return "WoW Classic Era"; }
static int forever_title_autostart_launch(int client)
{
    assert(client == wow_ready);
    if (wow_refused) return wow_canceled = 1;
    wow_started++;
    return 0;
}
static const char *latest = "99.0";

static uint64_t now_us(void) { return clock_us; }
static int ime_is_open(void) { return ime_open; }
int forever_title_game_starting(void) { return game_starting; }
static void render_menu(void) {}
static void title_desktop_installer_user_input(void) {}
static void apply_menu_result(struct forever_menu_result result);
static void on_pointer(const struct pointer_event *event, void *context)
{
    (void)context;
    if (forever_menu_is_open(&menu))
    {
        if (event->kind == POINTER_BUTTON && event->down && event->code == MOUSE_RIGHT)
            apply_menu_result(forever_menu_back(&menu));
        return;
    }
    forwarded++; /* to Battle.net */
    if (event->kind == POINTER_KEY && event->down && event->code == 0x2b) tabs++;
    if (event->kind == POINTER_BUTTON && event->down && event->code == MOUSE_RIGHT) clicks++;
}
static int physical_input_neutral(void);
static void close_menu(void)
{
    menu.page = FOREVER_MENU_CLOSED;
    pointer_cancel();
    input_draining = !physical_input_neutral();
}
static void open_menu(void)
{
    struct forever_menu_values values = {0};
    snprintf(values.latest, sizeof(values.latest), "%s", latest);
    pointer_cancel();
    forever_menu_open(&menu, &values);
    menu_pad = physical_pad;
    opened++;
}
static void apply_menu_result(struct forever_menu_result result)
{
    last = result.command;
    if (last == FOREVER_MENU_COMMAND_CLOSE) close_menu();
    if (last == FOREVER_MENU_COMMAND_ADDONS_SEARCH_IME) menu_ime_command = last;
}
#include "update-offer.inc"

static void sample(uint32_t pad, int connected, int intercepted)
{
    on_input(&(struct input_event){.kind = INPUT_PAD, .code = pad, .connected = connected,
                                   .intercepted = intercepted,
                                   .lx = 128, .ly = 128, .rx = 128, .ry = 128}, NULL);
}
static void frame_end(void)
{
    if (input_draining) end_draining(now_us());
    update_offer_frame();
    autostart_frame(now_us());
    clock_us += 16667;
}
static void frame(uint32_t pad) { sample(pad, 1, 0); frame_end(); }
static void touch(int fingers, uint32_t pad, int ms)
{
    clock_us += ms * 1000;
    on_input(&(struct input_event){.kind = INPUT_PAD, .code = pad, .connected = 1, .touches = fingers,
        .touch_id = 1, .touch_x = 500, .touch_y = 400, .pad_timestamp = clock_us,
        .lx = 128, .ly = 128, .rx = 128, .ry = 128}, NULL);
    if (input_draining) end_draining(now_us());
    pointer_frame(now_us(), on_pointer, NULL);
}
static void frames(int count, uint32_t pad) { while (count--) frame(pad); }
static void away(int off) { sample(0, !off, !off); frame_end(); }

static void offer(void)
{
    menu.page = FOREVER_MENU_CLOSED;
    last = FOREVER_MENU_COMMAND_NONE;
    frames(60, 0);
    title_desktop_update_offer();
    frame(0);
    assert(menu.page == FOREVER_MENU_CONFIRM_UPDATE && menu.offered);
}

static void autostart_again(void)
{
    menu.page = FOREVER_MENU_CLOSED;
    wow_ready = wow_started = wow_canceled = tabs = 0;
    hint[0] = 0; /* "Starting..." goes by itself */
    frames(60, 0);
    assert(!autostart_at && !hint[0]);
    wow_ready = 1;
}

static void test_autostart(void)
{
    latest = "99.0";
    /* Five whole seconds on the screen, once. */
    autostart_again();
    frame(0);
    assert(!strcmp(hint, "WoW Classic Era starts in 5    L1  Cancel"));
    frames(290, 0);
    assert(!wow_started && !strcmp(hint, "WoW Classic Era starts in 1    L1  Cancel"));
    frames(20, 0);
    assert(wow_started == 1 && !strcmp(hint, "Starting WoW Classic Era..."));
    frames(1000, 0);
    assert(wow_started == 1);

    /* L1 stops it and is not Battle.net's Shift+Tab, however long it is held,
     * while another button pressed meanwhile is Battle.net's. */
    autostart_again();
    frames(298, 0);
    forwarded = 0;
    frames(100, PAD_L1);
    assert(wow_canceled == 1 && !wow_started && !hint[0] && !forwarded);
    frames(2, PAD_L1 | PAD_R1);
    assert(tabs == 1);
    frames(3, 0);
    frames(3, PAD_L1); /* without a countdown it is what it was */
    assert(tabs == 2 && wow_canceled == 1);
    frames(1000, 0);
    assert(!wow_started);
    /* Held since before the countdown: that press was for Battle.net. */
    autostart_again();
    wow_ready = 0;
    frames(3, PAD_L1);
    wow_ready = 1;
    frames(3, PAD_L1);
    assert(!wow_canceled && autostart_at);
    frames(2, 0);
    frames(2, PAD_L1);
    assert(wow_canceled == 1);

    /* The menu, its question, the keyboard and work that began all start the
     * five seconds again. */
    for (int way = 0; way < 4; way++)
    {
        autostart_again();
        frames(290, 0);
        if (way == 0) frame(PAD_OPTIONS);
        else if (way == 1) title_desktop_update_offer();
        else if (way == 2) ime_open = 1;
        else wow_ready = 0;
        frames(600, 0);
        assert(!wow_started && !autostart_at && !hint[0] && forever_menu_is_open(&menu) == (way < 2));
        ime_open = 0;
        wow_ready = 1;
        if (way < 2) close_menu();
        frames(290, 0);
        assert(!wow_started && autostart_at);
        frames(20, 0);
        assert(wow_started == 1);
    }
    /* L1 in the open menu belongs to the menu. */
    autostart_again();
    open_menu();
    frames(5, 0);
    frames(5, PAD_L1);
    assert(!wow_canceled);
    /* The controller goes away with L1 held. */
    autostart_again();
    frames(5, 0);
    frames(2, PAD_L1);
    forwarded = tabs = 0;
    for (int i = 0; i < 10; i++) away(i & 1);
    frames(5, PAD_L1); /* still held when it is back */
    assert(!tabs && !forwarded);
    frames(2, 0);
    frames(2, PAD_L1);
    assert(tabs == 1 && wow_canceled == 1);
    /* Back with L1 held: that press was for the PS5's own menu. */
    autostart_again();
    frames(5, 0);
    away(0);
    frames(5, PAD_L1);
    assert(!wow_canceled && autostart_at);
    frames(2, 0);
    frames(2, PAD_L1);
    assert(wow_canceled == 1);
    /* Battle.net restarted between two looks: five seconds for the new one. */
    autostart_again();
    frames(290, 0);
    wow_ready = 2;
    frames(290, 0);
    assert(!wow_started);
    frames(20, 0);
    assert(wow_started == 1);
    /* Play was pressed at the last moment. */
    autostart_again();
    wow_refused = 1;
    frames(400, 0);
    assert(!wow_started && !autostart_at && !hint[0]);
    wow_refused = 0;
    autostart_again();
    wow_ready = 0;
}

int main(void)
{
    forever_menu_init(&menu);
    pointer_init(1920, 1080);
    /* A press at that moment was for Battle.net, also when it is held for long. */
    offer();
    frames(3, PAD_CROSS);
    frames(3, 0);
    frames(3, PAD_CROSS);
    frames(200, PAD_CROSS);
    assert(!last && menu.page == FOREVER_MENU_CONFIRM_UPDATE);
    frames(2, 0);
    frame(PAD_CROSS);
    assert(last == FOREVER_MENU_COMMAND_UPDATE);

    /* Circle closes it, and does not reach Battle.net. */
    offer();
    frames(60, 0);
    forwarded = 0;
    frames(5, PAD_CIRCLE);
    assert(last == FOREVER_MENU_COMMAND_CLOSE && !forever_menu_is_open(&menu) && !forwarded);
    frames(60, 0);
    assert(!forever_menu_is_open(&menu)); /* until the next start */

    /* The PS5's own menu over it, or the controller off, during the wait and
     * after it: Cross is still held when it is back. */
    for (int way = 0; way < 4; way++)
    {
        offer();
        frames(way & 1 ? 60 : 0, 0);
        for (int i = 0; i < 60; i++) away(way & 2);
        frames(30, PAD_CROSS);
        assert(!last && menu.page == FOREVER_MENU_CONFIRM_UPDATE);
        frames(2, 0);
        frame(PAD_CROSS);
        assert(last == FOREVER_MENU_COMMAND_UPDATE);
    }
    /* The keyboard can be used meanwhile. */
    offer();
    for (int i = 0; i < 60; i++) away(1);
    assert(!input_draining);
    /* Two samples in one frame: the press was made before the end of the wait. */
    offer();
    frames(10, PAD_CROSS);
    clock_us += 1000000;
    sample(0, 1, 0);
    frame(PAD_CROSS);
    assert(!last);
    frames(2, 0);
    frame(PAD_CROSS);
    assert(last == FOREVER_MENU_COMMAND_UPDATE);

    /* It waits for an open menu and the keyboard, and for nothing after Play. */
    menu.page = FOREVER_MENU_CLOSED;
    frames(60, 0);
    opened = 0;
    open_menu();
    title_desktop_update_offer();
    frames(5, 0);
    assert(menu.page == FOREVER_MENU_MAIN && opened == 1);
    menu.page = FOREVER_MENU_CLOSED;
    ime_open = 1;
    frames(5, 0);
    assert(opened == 1);
    ime_open = 0;
    frame(0);
    assert(opened == 2 && menu.offered);
    menu.page = FOREVER_MENU_CLOSED;
    frames(60, 0);
    game_starting = 1;
    title_desktop_update_offer();
    frames(5, 0);
    game_starting = 0;
    frames(5, 0);
    assert(opened == 2);
    /* The version that is installed. */
    latest = "0.1";
    title_desktop_update_offer();
    frames(5, 0);
    assert(!forever_menu_is_open(&menu));

    /* A press with two fingers closes the menu. Lifting them afterwards is no
     * tap on Battle.net; the next tap is, and one in the menu closes it. */
    touch(0, 0, 500);
    open_menu();
    clicks = 0;
    touch(0, 0, 500);
    touch(2, 0, 500);
    touch(2, PAD_TOUCHPAD, 20);
    assert(!forever_menu_is_open(&menu) && input_draining);
    touch(2, 0, 30);
    assert(!input_draining);
    touch(2, 0, 20);
    touch(0, 0, 30);
    assert(!clicks);
    touch(2, 0, 50);
    touch(0, 0, 50);
    assert(clicks == 1);
    open_menu();
    touch(0, 0, 500);
    touch(2, 0, 50);
    touch(0, 0, 50);
    assert(!forever_menu_is_open(&menu) && clicks == 1);

    /* Triangle in Find: the same sample does nothing else. */
    menu.page = FOREVER_MENU_ADDON_PAGE;
    menu.addon_tab = FOREVER_ADDON_FIND;
    frames(60, 0);
    frame(PAD_TRIANGLE | PAD_CROSS);
    assert(menu_ime_command == FOREVER_MENU_COMMAND_ADDONS_SEARCH_IME && last == menu_ime_command);
    menu_ime_command = FOREVER_MENU_COMMAND_NONE;
    test_autostart();
    puts("update offer: all tests passed");
    return 0;
}

/* When the keyboard opens by itself in Battle.net: Wine's message goes through
 * the launcher's receiver. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../title/text-focus.h"
#define PS5_TITLE_EMBEDDED
#include "../../title/hub.c"

static struct text_focus focus;
static uint64_t now;
static int keyboard, opened, closed;

/* Runs frames, as the launcher does. */
static void run(unsigned milliseconds)
{
    for (unsigned i = 0; i < milliseconds; i += 10)
    {
        now += 10000;
        switch (text_focus_tick(&focus, keyboard, now))
        {
        case TEXT_FOCUS_OPEN: opened++; keyboard = focus.ours = 1; break;
        case TEXT_FOCUS_CLOSE: closed++; keyboard = 0; break;
        case TEXT_FOCUS_NONE: break;
        }
    }
}
static void start(void)
{
    memset(&focus, 0, sizeof(focus));
    now = 1000000000;
    keyboard = opened = closed = 0;
}

static struct ps5_desktop_text_input waiting;
int pw_desktop_title_connect(void) { return 1; }
int pw_desktop_title_send(const void *message, size_t size) { (void)message; (void)size; return 1; }
int pw_desktop_title_receive(void *message, size_t capacity)
{
    int size = (int)waiting.header.size;
    assert((size_t)size <= capacity);
    memcpy(message, &waiting, (size_t)size);
    waiting.header.size = 0;
    return size;
}
static void received(const void *message, void *context)
{
    struct ps5_desktop_text_input input;
    (void)context;
    memcpy(&input, message, sizeof(input));
    assert(input.header.type == PS5_DESKTOP_TEXT_INPUT);
    text_focus_report(&focus, input.active != 0, now);
}
static void lost(void *context) { (void)context; assert(0); }
static void report(int active)
{
    waiting = (struct ps5_desktop_text_input){{PS5_DESKTOP_TEXT_INPUT, sizeof(waiting)}, (uint32_t)active, 0};
    hub_poll(now);
}
static void press_moving(int before, int after)
{
    text_focus_press(&focus, 1, before, now);
    run(80);
    text_focus_press(&focus, 0, after, now);
}
static void press(int on_text) { press_moving(on_text, on_text); }

static uint32_t image[32 * 32];
static void box(int left, int top, int right, int bottom)
{
    for (int y = top; y <= bottom; y++)
        for (int x = left; x <= right; x++) image[y * 32 + x] = 0xff000000;
}

int main(void)
{
    hub_init(received, lost, NULL);

    /* A box is pressed: once, also when the report comes before the release. */
    start();
    text_focus_press(&focus, 1, 1, now);
    run(30);
    report(1);
    run(500);
    assert(!opened);
    text_focus_press(&focus, 0, 1, now);
    run(3000);
    assert(opened == 1 && keyboard && !closed);
    /* Closed by the player, it stays closed until the next press. */
    keyboard = 0;
    run(5000);
    assert(opened == 1);
    press(1); /* the same box: nothing new is reported */
    run(200);
    assert(opened == 1);
    run(100);
    assert(opened == 2);

    /* Another box of the same kind: lost and taken at once. */
    keyboard = 0;
    run(100);
    press(1);
    report(0);
    report(1);
    run(300);
    assert(opened == 3);

    /* One of another kind: only taken. */
    keyboard = 0;
    run(100);
    press(1);
    report(1);
    run(300);
    assert(opened == 4);

    /* From box to box while typing it stays open; it closes when the page goes. */
    for (int i = 0; i < 5; i++) { report(0); run(100); report(1); run(100); }
    assert(keyboard && !closed);
    report(0);
    run(400);
    assert(keyboard);
    run(200);
    assert(!keyboard && closed == 1);
    run(5000);
    assert(opened == 4);

    /* A page gives its box the focus: no keyboard until the box is pressed. */
    start();
    report(1);
    run(5000);
    assert(!opened);
    press(1);
    run(400);
    assert(opened == 1);

    /* "Games", "Use password": the page selects a box after the press. */
    start();
    press(0);
    run(50);
    report(1);
    run(4000);
    assert(!opened);
    press(1);
    run(400);
    assert(opened == 1);

    /* The same while another box had the focus. */
    keyboard = 0;
    run(100);
    text_focus_press(&focus, 1, 0, now);
    report(0);
    report(1);
    run(80);
    text_focus_press(&focus, 0, 0, now);
    run(4000);
    assert(opened == 1);

    /* "Use passkey": a new window reports a box where there is none. */
    start();
    press(0);
    run(900);
    report(1);
    run(4000);
    press(0);
    run(4000);
    assert(!opened);

    /* The cursor's image comes during a quick press, or changes as it ends. */
    start();
    press_moving(0, 1);
    report(1);
    run(400);
    assert(opened == 1);
    start();
    press_moving(1, 0);
    report(1);
    run(400);
    assert(opened == 1);

    /* A busy page selects the pressed box late; much later it is not the press. */
    start();
    press(1);
    run(800);
    report(1);
    run(200);
    assert(opened == 1);
    start();
    press(1);
    run(1200);
    report(1);
    run(4000);
    assert(!opened);

    /* A press on a page's text takes the focus from the box. */
    start();
    report(1);
    run(1000);
    press(1);
    run(50);
    report(0);
    run(4000);
    assert(!opened);

    /* One opened with L3 + R3 is not closed here, and a press before it is spent. */
    start();
    press(1);
    keyboard = 1;
    run(200);
    report(1);
    report(0);
    run(5000);
    assert(keyboard && !closed);
    keyboard = 0;
    report(1);
    run(5000);
    assert(!opened);

    /* The cursor of text, and others. */
    box(13, 7, 14, 8); box(17, 7, 18, 8); box(15, 8, 16, 23); box(13, 23, 14, 24); box(17, 23, 18, 24);
    assert(text_focus_cursor(image, 32, 32, 16, 16));
    assert(!text_focus_cursor(image, 32, 32, 16, 7)); /* points with its end */
    memset(image, 0, sizeof(image));
    assert(!text_focus_cursor(image, 32, 32, 16, 16));
    box(0, 0, 11, 18);
    assert(!text_focus_cursor(image, 32, 32, 0, 0));
    memset(image, 0, sizeof(image));
    box(5, 1, 21, 22);
    assert(!text_focus_cursor(image, 32, 32, 9, 1));

    puts("text focus: box, page, box to box, buttons, quick press, beside, own and other keyboard, cursor PASS");
    return 0;
}

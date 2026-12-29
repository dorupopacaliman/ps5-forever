/* When the on-screen keyboard opens and closes by itself in Battle.net.
 *
 * Wine reports a text box taking or losing the focus, but a page also gives it
 * to a box by itself. So only a press of Cross or the touchpad opens the
 * keyboard, once: on a box, or on what brings one up. */
#ifndef PS5_TITLE_TEXT_FOCUS_H
#define PS5_TITLE_TEXT_FOCUS_H

#include <stdint.h>

#define TEXT_FOCUS_FOLLOWS_US 3000000 /* a press may load a page with a box */
#define TEXT_FOCUS_SETTLE_US 100000
#define TEXT_FOCUS_KEPT_US 250000     /* by then a press beside the box took its focus */
#define TEXT_FOCUS_LOST_US 500000     /* from one box of a code to the next it is lost and taken */

enum text_focus_action { TEXT_FOCUS_NONE, TEXT_FOCUS_OPEN, TEXT_FOCUS_CLOSE };

struct text_focus
{
    int active;   /* a box has the focus */
    int unasked;  /* it got it without a press, and was not pressed since */
    int ours;     /* the keyboard that is open was opened here */
    int armed;    /* a press that did not open the keyboard yet */
    int held;
    int on_text;  /* the cursor was the one of text */
    uint64_t taken_at, lost_at, pressed_at, released_at;
};

/* The programs are gone; a keyboard opened here still closes. */
static inline void text_focus_reset(struct text_focus *focus)
{
    int ours = focus->ours;
    *focus = (struct text_focus){.ours = ours};
}

static inline void text_focus_report(struct text_focus *focus, int active, uint64_t now)
{
    if (!active)
    {
        if (focus->active) focus->lost_at = now;
        focus->active = 0;
        return;
    }
    /* Between boxes of different kinds it is only taken. */
    int moved = focus->active || (focus->lost_at && now - focus->lost_at < TEXT_FOCUS_LOST_US);
    focus->active = 1;
    focus->taken_at = now;
    if (moved) return;
    focus->unasked = !focus->pressed_at || now - focus->pressed_at > TEXT_FOCUS_FOLLOWS_US;
}

static inline void text_focus_press(struct text_focus *focus, int down, int on_text, uint64_t now)
{
    focus->held = down;
    if (!down)
    {
        focus->released_at = now;
        return;
    }
    focus->armed = 1;
    focus->on_text = on_text;
    focus->pressed_at = now;
}

/* Every frame. After OPEN the caller sets `ours` if the keyboard did open. */
static inline enum text_focus_action text_focus_tick(struct text_focus *focus, int keyboard, uint64_t now)
{
    if (keyboard)
    {
        focus->armed = focus->held = 0;
        if (!focus->ours || focus->active || now - focus->lost_at < TEXT_FOCUS_LOST_US) return TEXT_FOCUS_NONE;
        focus->ours = 0;
        return TEXT_FOCUS_CLOSE;
    }
    focus->ours = 0;
    if (!focus->armed || focus->held) return TEXT_FOCUS_NONE;
    if (now - focus->released_at > TEXT_FOCUS_FOLLOWS_US) focus->armed = 0;
    if (!focus->armed || !focus->active) return TEXT_FOCUS_NONE;
    if (focus->taken_at >= focus->pressed_at)
    {
        if (now - focus->taken_at < TEXT_FOCUS_SETTLE_US) return TEXT_FOCUS_NONE;
    }
    else if (now - focus->released_at < TEXT_FOCUS_KEPT_US || !(focus->on_text || focus->unasked))
        return TEXT_FOCUS_NONE;
    focus->armed = focus->unasked = 0;
    return TEXT_FOCUS_OPEN;
}

/* The I-beam, by its image: tall, thin and pointing with its middle. */
static inline int text_focus_cursor(const uint32_t *pixels, unsigned width, unsigned height,
                                    int hotspot_x, int hotspot_y)
{
    int left = (int)width, right = -1, top = (int)height, bottom = -1;
    for (int y = 0; y < (int)height; y++)
        for (int x = 0; x < (int)width; x++)
        {
            if (!(pixels[(unsigned)y * width + (unsigned)x] >> 24)) continue;
            if (x < left) left = x;
            if (x > right) right = x;
            if (y < top) top = y;
            if (y > bottom) bottom = y;
        }
    int wide = right - left + 1, tall = bottom - top + 1;
    return right >= 0 && tall >= 12 && wide * 2 <= tall &&
           hotspot_x >= left && hotspot_x <= right &&
           hotspot_y >= top + tall / 4 && hotspot_y <= bottom - tall / 4;
}

#endif

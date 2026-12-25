#include "battlenet_button.h"
#include <assert.h>
#include <stdio.h>

static const struct battlenet_button_view nothing = {0};
static const struct battlenet_button_view icon = {.icon = 1};
static const struct battlenet_button_view restarted = {.icon = 2};
static const struct battlenet_button_view login = {.icon = 1, .covered = 1};
static const struct battlenet_button_view main_window = {.icon = 1, .covered = 1, .main = 1};
static const struct battlenet_button_view minimized = {.icon = 1, .minimized = 1};
static const struct battlenet_button_view minimized_no_icon = {.minimized = 1};
static const struct battlenet_button_view game = {.icon = 1, .minimized = 1, .covered = 1};

static int run(struct battlenet_button *state, const struct battlenet_button_view *view, int checks)
{
    int shown = 0;
    while (checks--) shown = battlenet_button_update(state, view);
    return shown;
}

static int ever(struct battlenet_button *state, const struct battlenet_button_view *view, int checks)
{
    int shown = 0;
    while (checks--) shown |= battlenet_button_update(state, view);
    return shown;
}

int main(void)
{
    struct battlenet_button state = {0};

    /* Start-up never shows it, however slow each step is. */
    assert(!ever(&state, &nothing, 1000));
    assert(!ever(&state, &icon, 1000));
    assert(!ever(&state, &login, 1000));
    assert(!ever(&state, &icon, 1000));
    assert(!ever(&state, &main_window, 1000));

    /* Minimized: shown at once, gone with the window back or a game on top. */
    assert(run(&state, &minimized, BATTLENET_BUTTON_MINIMIZED_DELAY));
    assert(run(&state, &minimized, 1000));
    assert(!run(&state, &main_window, 1));
    assert(!ever(&state, &game, 1000));
    assert(run(&state, &minimized_no_icon, BATTLENET_BUTTON_MINIMIZED_DELAY));
    assert(!run(&state, &main_window, 1));

    /* Closed to the tray: shown after the delay, and it stays. */
    assert(!ever(&state, &icon, BATTLENET_BUTTON_CLOSED_DELAY - 1));
    assert(run(&state, &icon, 1));
    assert(run(&state, &icon, 1000));

    /* Battle.net exits and starts again: hidden, as at the first start. */
    assert(!ever(&state, &nothing, 1000));
    assert(!ever(&state, &icon, 1000));

    /* It replaces itself between two checks: also as at the first start. */
    assert(!ever(&state, &main_window, 1000));
    assert(!ever(&state, &restarted, 1000));

    /* A minimized login window can be brought back too. */
    assert(run(&state, &minimized, BATTLENET_BUTTON_MINIMIZED_DELAY));

    puts("BATTLENET_BUTTON startup=hidden minimized=shown closed_to_tray=shown game=hidden");
    return 0;
}

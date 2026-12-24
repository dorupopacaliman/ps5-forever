#include "tray_visibility.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    struct tray_visibility state = {0};
    int i;

    /* Battle.net adds its icon a little before its window: never shown. */
    for (i = 1; i < TRAY_VISIBILITY_DELAY; i++) assert(!tray_visibility_update(&state, 1, 0));
    for (i = 0; i < 100; i++) assert(!tray_visibility_update(&state, 1, 1));

    /* It closes to the tray: shown after the delay, and it stays. */
    for (i = 1; i < TRAY_VISIBILITY_DELAY; i++) assert(!tray_visibility_update(&state, 1, 0));
    for (i = 0; i < 100; i++) assert(tray_visibility_update(&state, 1, 0));

    /* Its window is back: hidden at once, and the delay starts again. */
    assert(!tray_visibility_update(&state, 1, 1));
    assert(!tray_visibility_update(&state, 1, 0));

    /* No icons, no tray window. */
    for (i = 0; i < 100; i++) tray_visibility_update(&state, 1, 0);
    assert(!tray_visibility_update(&state, 0, 0));

    puts("TRAY_VISIBILITY startup=hidden window=hidden closed_to_tray=shown");
    return 0;
}

#ifndef PS5_TITLE_ADDONFORGE_SESSION_H
#define PS5_TITLE_ADDONFORGE_SESSION_H

#include <stddef.h>
#include "forever-menu.h"

/* The Addons page's connection to the addon service. One thread owns the
 * service's life and every request to it: it loads the page's lists one after
 * the other, lets a new wish interrupt a list that is loading, and never
 * interrupts a change. The callbacks run on that thread. */
struct addonforge_session_host
{
    int (*channels)(struct forever_addon_install *channels, size_t *count);
    int (*secret)(char token[65]);
    /* Starts the core and the native worker; both may still be booting. Can
     * wait with addonforge_session_retry(). */
    int (*start)(const char *core_token, const char *worker_token);
    int (*stop)(const char *worker_token);
    void (*log)(const char *format, ...) __attribute__((format(printf, 1, 2)));
    /* Waits until the page has room, and returns nonzero if it closed instead. */
    int (*snapshot)(const struct forever_addon_snapshot *snapshot);
    void (*zip)(const struct forever_addon_zip *zip);
    void (*progress)(const char *text, unsigned epoch);
    unsigned short port; /* 0: the core's own */
    unsigned patience_ms; /* 0: as long as Battle.net's start needs */
    const char *saved;   /* file: what was installed, shown while the service starts */
};

/* From `start`, besides errno: what it needs is not there. */
#define ADDONFORGE_ERROR_STARTING 10001 /* Battle.net, whose helper starts the core */
#define ADDONFORGE_ERROR_ELFLDR   10002 /* the ELF loader that starts the worker */

/* Until `attempt` returns 0 or a negative error. A positive one means "not there
 * yet": it is tried again for `limit_ms` and while the page is open, which shows
 * `why` when it takes longer, and then returned as a negative one. -ECANCELED
 * when the page closed. */
int addonforge_session_retry(int (*attempt)(void *), void *context, unsigned limit_ms, const char *why);
int addonforge_session_init(const struct addonforge_session_host *host);
int addonforge_session_action(enum forever_menu_command command, unsigned channel,
                              const char *key);
/* An answer with another epoch belongs to a page or a WoW that is gone. */
unsigned addonforge_session_epoch(void);
/* CLOSE, not asked for by the user. Returns the epoch it made. */
/* Battle.net needs the core's place now. The service stops and, while the page
 * stays open, starts again and loads what was cut off: returns 1. While it is
 * changing something, which cannot be repeated, the page is closed instead:
 * returns 0, and the epoch from which on a page is a later one. */
int addonforge_session_yield(unsigned *closed);

#endif

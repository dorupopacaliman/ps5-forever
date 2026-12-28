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
    /* Starts the core and the native worker; both may still be booting. */
    int (*start)(const char *core_token, const char *worker_token);
    int (*stop)(const char *worker_token);
    void (*log)(const char *format, ...) __attribute__((format(printf, 1, 2)));
    /* Waits until the page has room, and returns nonzero if it closed instead. */
    int (*snapshot)(const struct forever_addon_snapshot *snapshot);
    void (*zip)(const struct forever_addon_zip *zip);
    void (*progress)(const char *text, unsigned epoch);
    unsigned short port; /* 0: the core's own */
    const char *saved;   /* file: what was installed, shown while the service starts */
};

int addonforge_session_init(const struct addonforge_session_host *host);
int addonforge_session_action(enum forever_menu_command command, unsigned channel,
                              const char *key);
/* An answer with another epoch belongs to a page or a WoW that is gone. */
unsigned addonforge_session_epoch(void);
/* CLOSE, not asked for by the user. Returns the epoch it made. */
unsigned addonforge_session_pause(void);

#endif

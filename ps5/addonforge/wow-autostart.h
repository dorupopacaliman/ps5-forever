/* The WoW versions that can be started without the user, and how each part calls
 * them. Shared by the launcher, its menu and the Windows helper, so that only
 * these ever reach Battle.net's command line. Tested on a console: WoW Forever.
 * Without the test versions (PTR, Beta): no command is known for them. */
#ifndef FOREVER_WOW_AUTOSTART_H
#define FOREVER_WOW_AUTOSTART_H

#include <stddef.h>
#include <string.h>

struct wow_autostart
{
    const char *name;    /* in the menu */
    const char *folder, *product; /* of the installation: its .flavor.info */
    const char *uid;     /* Battle.net's own name, and the setting's */
    const char *active;  /* in Battle.net's log while its page is open */
    const char *command; /* "launch ...": starts the last selected one of these */
};

/* The menu's order. A setting is an index counted from 1; 0 is Off. */
static const struct wow_autostart wow_autostarts[] = {
    {"WoW Forever", "_forever_", "wowf", "wowf", "WoW_wowf", "WoWF"},
    {"WoW Retail", "_retail_", "wow", "wow", "WoW_retail", "WoW"},
    {"WoW Classic", "_classic_", "wow_classic", "wow_classic", "WoW_wow_classic", "WoWC"},
    {"WoW Classic Era", "_classic_era_", "wow_classic_era", "wow_classic_era", "WoW_wow_classic_era", "WoWC"},
    {"WoW Anniversary", "_anniversary_", "wow_anniversary", "wow_classic_anniversary",
     "WoW_wow_classic_anniversary", "WoWC"},
};
#define WOW_AUTOSTARTS ((int)(sizeof(wow_autostarts) / sizeof(wow_autostarts[0])))

/* The setting for a name of `length` bytes, or 0. */
static inline int wow_autostart_find(const char *uid, size_t length)
{
    for (int i = 0; i < WOW_AUTOSTARTS; i++)
        if (strlen(wow_autostarts[i].uid) == length && !memcmp(wow_autostarts[i].uid, uid, length)) return i + 1;
    return 0;
}

#endif

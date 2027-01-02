/* Starting WoW by itself: what Battle.net's own log says. WoW can be started
 * once the user is signed in, Battle.net has checked the installed game and found
 * it up to date, and has the page of that very version open. Plain C, so the
 * host tests cover it. */
#ifndef FOREVER_AUTOSTART_H
#define FOREVER_AUTOSTART_H

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "wow-channels.h"
#include "../../addonforge/wow-autostart.h"

/* The installed versions that can be started, as bits of 1 << setting, and where
 * they are. Whatever is unclear about a folder leaves its version out. */
struct autostart_installed
{
    unsigned versions, twice;
    struct wow_channel channel[WOW_AUTOSTARTS];
};

static inline int autostart_installed_visit(const struct wow_channel *channel, void *opaque)
{
    struct autostart_installed *installed = opaque;
    for (int i = 0; i < WOW_AUTOSTARTS; i++)
    {
        const struct wow_autostart *game = &wow_autostarts[i];
        if (strcasecmp(channel->folder, game->folder)) continue;
        if (installed->versions & 2u << i) installed->twice |= 2u << i;
        if (channel->executable[0] && channel->unix_loader[0] &&
            (!strcmp(channel->product, game->product) || !strcmp(channel->product, game->uid)))
        {
            installed->versions |= 2u << i;
            installed->channel[i] = *channel;
        }
        else installed->twice |= 2u << i;
    }
    return 0;
}

static inline int autostart_installed_read(const char *prefix, struct autostart_installed *installed)
{
    int error;
    installed->versions = installed->twice = 0;
    error = wow_channels_scan(prefix, autostart_installed_visit, installed);
    installed->versions = error ? 0 : installed->versions & ~installed->twice;
    return error;
}

struct autostart_log
{
    const struct wow_autostart *game;
    char name[64];  /* the log followed, or at first the newest one of earlier starts */
    char line[256]; /* the beginning of the line being read */
    size_t length;
    int signed_in, checked, up_to_date, launched;
    int active, left; /* its page is open; it was, and the user has opened another */
    int file, client; /* for autostart_log_poll: -1 at first, and which Battle.net since then */
};

/* Battle.net makes a new log at each start: battle.net-20270102T141715.824678.log.
 * Finds the newest one after log->name: 1 and its name, 0 for none, or -errno. */
static inline int autostart_log_newer(const struct autostart_log *log, const char *folder,
                                      char name[sizeof(log->name)])
{
    static const char prefix[] = "battle.net-2";
    struct dirent *entry;
    DIR *directory = opendir(folder);
    int found = 0, error;
    if (!directory) return errno == ENOENT ? 0 : -errno;
    strcpy(name, log->name);
    while (errno = 0, (entry = readdir(directory)))
    {
        size_t length = strlen(entry->d_name);
        if (length < sizeof(log->name) && length > 4 && !strcmp(entry->d_name + length - 4, ".log") &&
            !strncmp(entry->d_name, prefix, sizeof(prefix) - 1) && strcmp(entry->d_name, name) > 0)
        {
            memcpy(name, entry->d_name, length + 1);
            found = 1;
        }
    }
    error = errno;
    closedir(directory);
    return error ? -error : found;
}

/* A new log is a new Battle.net: what the last one said does not count. */
static inline void autostart_log_follow(struct autostart_log *log, const char *name)
{
    snprintf(log->name, sizeof(log->name), "%s", name);
    log->length = 0;
    log->signed_in = log->checked = log->up_to_date = log->launched = log->active = log->left = 0;
}

/* A whole name: "wow" is also the beginning of most others. What was cut off a
 * long line is not the end of a name. */
static inline int autostart_log_name(const struct autostart_log *log, const char *at, const char *name, char end)
{
    size_t length = strlen(name);
    if (strncmp(at, name, length)) return 0;
    at += length;
    if (end) return *at == end;
    return *at ? *at == ' ' || *at == '\r' : log->length < sizeof(log->line) - 1;
}

static inline void autostart_log_line(struct autostart_log *log)
{
    static const char state[] = "InstallState (", operation[] = "): currentOperation=";
    static const char checked[] = "Game finished versioning ", active[] = "Active product set to: ";
    const char *at, *uid = log->game->uid;
    if ((at = strstr(log->line, state)))
    {
        at += sizeof(state) - 1;
        if (!autostart_log_name(log, at, uid, ')')) return;
        at += strlen(uid);
        if (strncmp(at, operation, sizeof(operation) - 1)) return;
        log->up_to_date = !strncmp(at + sizeof(operation) - 1, "UpToDate ", 9) && strstr(at, " installed=1 ");
    }
    else if ((at = strstr(log->line, checked)))
        log->checked |= autostart_log_name(log, at + sizeof(checked) - 1, uid, 0);
    else if ((at = strstr(log->line, active)))
    {
        int now = autostart_log_name(log, at + sizeof(active) - 1, log->game->active, 0);
        log->left |= log->active && !now;
        log->active = now;
    }
    else if (strstr(log->line, "Logged into Battle.net successfully")) log->signed_in = 1;
    else if (strstr(log->line, "LaunchBinary: uid=")) log->launched = 1; /* Play was pressed */
}

/* Lines arrive in any pieces; the end of a long one is not needed. */
static inline void autostart_log_read(struct autostart_log *log, const char *data, size_t size)
{
    for (size_t i = 0; i < size; i++)
        if (data[i] == '\n')
        {
            log->line[log->length] = 0;
            autostart_log_line(log);
            log->length = 0;
        }
        else if (data[i] && log->length < sizeof(log->line) - 1) log->line[log->length++] = data[i];
}

static inline int autostart_log_ready(const struct autostart_log *log)
{
    return log->signed_in && log->checked && log->up_to_date && log->active && !log->left && !log->launched;
}

/* Reads on. Which Battle.net WoW can be started in, counted from 1, or 0. That
 * is 0 also whenever it cannot be told: a new log that does not open yet means
 * that the Battle.net of the last one is gone, and `ready` says so before that
 * log is opened and read. */
static inline int autostart_log_poll(struct autostart_log *log, const char *folder, atomic_int *ready)
{
    char name[sizeof(log->name)], path[512], data[16384];
    ssize_t size = 1;
    int found = autostart_log_newer(log, folder, name);
    if (found) atomic_store(ready, 0);
    if (found < 0) return 0;
    if (found)
    {
        if (log->file >= 0) close(log->file);
        snprintf(path, sizeof(path), "%s/%s", folder, name);
        if ((log->file = open(path, O_RDONLY)) < 0) return 0;
        autostart_log_follow(log, name);
        log->client++;
    }
    if (log->file < 0) return 0;
    /* One megabyte at a time, so that the launcher can close meanwhile. */
    for (int i = 0; i < 64 && (size = read(log->file, data, sizeof(data))) > 0; i++)
        autostart_log_read(log, data, (size_t)size);
    return !size && autostart_log_ready(log) ? log->client : 0;
}

#endif

/* Starting WoW Forever by itself: what Battle.net's own log says. WoW can be
 * started once the user is signed in and Battle.net has checked the installed
 * game and found it up to date. Plain C, so the host tests cover it. */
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

struct autostart_log
{
    char name[64];  /* the log followed, or at first the newest one of earlier starts */
    char line[256]; /* the beginning of the line being read */
    size_t length;
    int signed_in, checked, up_to_date, launched;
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
    log->signed_in = log->checked = log->up_to_date = log->launched = 0;
}

static inline void autostart_log_line(struct autostart_log *log)
{
    static const char state[] = "InstallState (wowf): currentOperation=";
    static const char checked[] = "Game finished versioning wowf";
    const char *at = strstr(log->line, state);
    if (at)
        log->up_to_date = !strncmp(at + sizeof(state) - 1, "UpToDate ", 9) && strstr(at, " installed=1 ");
    else if ((at = strstr(log->line, checked)))
        log->checked |= (unsigned char)at[sizeof(checked) - 1] <= ' '; /* the end of the line */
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
            log->length = 0;
            autostart_log_line(log);
        }
        else if (data[i] && log->length < sizeof(log->line) - 1) log->line[log->length++] = data[i];
}

static inline int autostart_log_ready(const struct autostart_log *log)
{
    return log->signed_in && log->checked && log->up_to_date && !log->launched;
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

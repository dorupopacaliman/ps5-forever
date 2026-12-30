/* The newest release on GitHub, for a line in the menu: asked for at most once
 * a day, never downloaded. The answer is kept in a file, "<asked> <version>". */
#ifndef FOREVER_UPDATE_H
#define FOREVER_UPDATE_H

#include <stdlib.h>
#include "forever-download.h"
#include "forever-setup.h"

#define FOREVER_UPDATE_URL "https://api.github.com/repos/dorupopacaliman/ps5-forever/releases/latest"
#define FOREVER_UPDATE_REPLY_BYTES (256 * 1024)
#define FOREVER_UPDATE_SECONDS (24 * 60 * 60)

struct forever_update
{
    long long asked; /* seconds since 1970, also when there was no answer */
    char latest[24];
};

/* Two or three numbers with dots between them, as this project's releases are named. */
static inline int forever_update_version(const char *text, size_t length, char version[24])
{
    char copy[24];
    unsigned number[3];
    int end = 0;
    if (length >= sizeof(copy)) return EINVAL;
    memcpy(copy, text, length);
    copy[length] = 0;
    if (strspn(copy, "0123456789.") != length ||
        sscanf(copy, "%4u.%4u%n.%4u%n", &number[0], &number[1], &end, &number[2], &end) < 2 ||
        (size_t)end != length) return EINVAL;
    memcpy(version, copy, length + 1);
    return 0;
}

/* The release's own "tag_name" in GitHub's whole answer: not one in a text, in
 * something nested, or in an answer that was cut off. */
static inline int forever_update_parse(const char *json, char version[24])
{
    static const char name[] = "tag_name";
    char found[24] = {0};
    int depth = 0;
    const char *at = json + strspn(json, " \t\r\n");
    if (*at != '{') return EINVAL;
    for (; *at; at++)
    {
        const char *begin = at + 1;
        if (*at == '{' || *at == '[') depth++;
        else if ((*at == '}' || *at == ']') && !--depth) break;
        if (*at != '"') continue;
        for (at = begin; *at && *at != '"'; at++) if (*at == '\\' && at[1]) at++;
        if (!*at) return EINVAL;
        if (depth != 1 || (size_t)(at - begin) != sizeof(name) - 1 || memcmp(begin, name, sizeof(name) - 1)) continue;
        begin = at + 1 + strspn(at + 1, " \t\r\n");
        if (*begin != ':') continue; /* a value */
        begin += 1 + strspn(begin + 1, " \t\r\n");
        if (*begin != '"' || !(at = strchr(begin + 1, '"')) ||
            forever_update_version(begin + 1, (size_t)(at - begin - 1), found)) return EINVAL;
    }
    if (*at != '}' || at[1 + strspn(at + 1, " \t\r\n")] || !found[0]) return EINVAL;
    memcpy(version, found, sizeof(found));
    return 0;
}

/* Without a file, or with one that says something else, nothing is known. */
static inline void forever_update_load(const char *path, struct forever_update *update)
{
    char text[64], version[32] = {0};
    *update = (struct forever_update){0};
    if (forever_read_file(path, text, sizeof(text)) < 0 ||
        sscanf(text, "%18lld %31s", &update->asked, version) < 1) return;
    forever_update_version(version, strlen(version), update->latest);
}

static inline int forever_update_save(const char *path, const struct forever_update *update)
{
    char text[64];
    int length = snprintf(text, sizeof(text), "%lld %s\n", update->asked, update->latest);
    return forever_write_file(path, text, (size_t)length);
}

/* Also when the console's clock was set back. */
static inline int forever_update_due(const struct forever_update *update, long long now)
{
    return update->asked > now || now - update->asked >= FOREVER_UPDATE_SECONDS;
}

/* Asks GitHub when a day has passed. Zero: nothing was due, or `path` has the
 * answer. `download` brings what cancels and observes the request. */
static inline int forever_update_check(const char *path, long long now, struct forever_download *download,
                                       const char **step)
{
    struct forever_https http = {-1, -1, -1, -1};
    struct forever_update update;
    char reply_path[1024], part[1024], *reply = NULL;
    uint64_t total, length;
    int result;
    forever_update_load(path, &update);
    if (!forever_update_due(&update, now)) return 0;
    /* First of all: what fails is not tried again at every start. */
    update.asked = now;
    *step = "saving the time of the check";
    if ((result = forever_update_save(path, &update))) return result;
    snprintf(reply_path, sizeof(reply_path), "%s.reply", path);
    snprintf(part, sizeof(part), "%s.part", path);
    download->url = FOREVER_UPDATE_URL;
    download->part = part;
    download->destination = reply_path;
    download->cap = FOREVER_UPDATE_REPLY_BYTES - 1;
    if (!(result = forever_https_open(&http, step)))
        result = forever_download_run(http.tmpl, download, step, &total, &length);
    forever_https_close(&http);
    if (result) return result;
    *step = "reading the answer";
    if (!(reply = malloc(FOREVER_UPDATE_REPLY_BYTES))) result = ENOMEM;
    else if (forever_read_file(reply_path, reply, FOREVER_UPDATE_REPLY_BYTES) < 0) result = EIO;
    else if (!(result = forever_update_parse(reply, update.latest)))
    {
        *step = "saving the answer";
        result = forever_update_save(path, &update);
    }
    free(reply);
    unlink(reply_path);
    return result;
}

#endif

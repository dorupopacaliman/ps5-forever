/* The newest release on GitHub: its version, for a line in the menu, is asked for
 * at most once a day and kept in a file, "<asked> <version>". What is installed
 * is never taken from that file, but asked for again (forever_update_newest). */
#ifndef FOREVER_UPDATE_H
#define FOREVER_UPDATE_H

#include <stdlib.h>
#include "forever-download.h"
#include "forever-setup.h"

#define FOREVER_UPDATE_URL "https://api.github.com/repos/dorupopacaliman/ps5-forever/releases/latest"
#define FOREVER_UPDATE_DOWNLOAD_URL "https://github.com/dorupopacaliman/ps5-forever/releases/download/"
#define FOREVER_UPDATE_ASSET "PPSA99030.zip"
#define FOREVER_UPDATE_MAX_BYTES (2ull << 30)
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

struct forever_release
{
    char version[24], sha256[65];
    uint64_t size; /* zero: nothing to install, only a version */
};

static inline int forever_update_is(const char *text, size_t length, const char *name)
{
    return length == strlen(name) && !memcmp(text, name, length);
}

/* The release's own "tag_name" and its one PPSA99030.zip in GitHub's whole
 * answer: not one in a text, in something else nested, or in an answer that was
 * cut off. */
static inline int forever_update_parse(const char *json, struct forever_release *release)
{
    static const char digest_kind[] = "sha256:";
    struct forever_release found = {0}, asset = {0};
    int depth = 0, assets = 0, named = 0, count = 0;
    const char *at = json + strspn(json, " \t\r\n");
    if (*at != '{') return EINVAL;
    for (; *at; at++)
    {
        const char *begin = at + 1, *value;
        size_t length, value_length = 0;
        if (*at == '{' || *at == '[')
        {
            if (++depth == 3) named = 0, asset = (struct forever_release){0};
        }
        else if (*at == '}' || *at == ']')
        {
            if (depth == 3 && assets && named)
            {
                count++;
                memcpy(found.sha256, asset.sha256, sizeof(found.sha256));
                found.size = asset.size;
            }
            if (!--depth) break;
        }
        if (*at != '"') continue;
        for (at = begin; *at && *at != '"'; at++) if (*at == '\\' && at[1]) at++;
        if (!*at) return EINVAL;
        length = (size_t)(at - begin);
        value = at + 1 + strspn(at + 1, " \t\r\n");
        if (*value != ':' || (depth != 1 && !(depth == 3 && assets))) continue;
        value += 1 + strspn(value + 1, " \t\r\n");
        if (depth == 1) assets = forever_update_is(begin, length, "assets") && *value == '[';
        if (*value == '"')
        {
            const char *end = ++value;
            while (*end && *end != '"') end += *end == '\\' && end[1] ? 2 : 1;
            if (!*end) return EINVAL;
            value_length = (size_t)(end - value);
            if (depth == 1 && forever_update_is(begin, length, "tag_name") &&
                forever_update_version(value, value_length, found.version)) return EINVAL;
            if (depth == 3 && forever_update_is(begin, length, "name"))
                named = forever_update_is(value, value_length, FOREVER_UPDATE_ASSET);
            if (depth == 3 && forever_update_is(begin, length, "digest") &&
                value_length == sizeof(digest_kind) - 1 + 64 &&
                !memcmp(value, digest_kind, sizeof(digest_kind) - 1) &&
                strspn(value + sizeof(digest_kind) - 1, "0123456789abcdef") == 64)
                memcpy(asset.sha256, value + sizeof(digest_kind) - 1, 64);
            at = end;
        }
        else if (depth == 3 && forever_update_is(begin, length, "size"))
        {
            const char *end = value;
            if (forever_download_number(&end, value + strspn(value, "0123456789"), &asset.size)) asset.size = 0;
        }
    }
    if (*at != '}' || at[1 + strspn(at + 1, " \t\r\n")] || !found.version[0]) return EINVAL;
    if (count != 1 || !found.sha256[0] || found.size > FOREVER_UPDATE_MAX_BYTES) found.size = 0;
    *release = found;
    return 0;
}

/* Asks GitHub now. `download` brings what cancels and observes the request. */
static inline int forever_update_newest(int tmpl, struct forever_download *download,
                                        struct forever_release *release, const char **step)
{
    char *reply = malloc(FOREVER_UPDATE_REPLY_BYTES);
    uint64_t total, length;
    int result;
    *step = "reading the answer";
    if (!reply) return ENOMEM;
    download->url = FOREVER_UPDATE_URL;
    download->memory = reply;
    download->cap = FOREVER_UPDATE_REPLY_BYTES - 1;
    if (!(result = forever_download_run(tmpl, download, step, &total, &length)))
    {
        *step = "reading the answer";
        reply[total] = 0;
        result = forever_update_parse(reply, release);
    }
    download->memory = NULL;
    free(reply);
    return result;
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
    struct forever_release release;
    struct forever_update update;
    int result;
    forever_update_load(path, &update);
    if (!forever_update_due(&update, now)) return 0;
    /* First of all: what fails is not tried again at every start. */
    update.asked = now;
    *step = "saving the time of the check";
    if ((result = forever_update_save(path, &update))) return result;
    if (!(result = forever_https_open(&http, step)))
        result = forever_update_newest(http.tmpl, download, &release, step);
    forever_https_close(&http);
    if (result) return result;
    *step = "saving the answer";
    memcpy(update.latest, release.version, sizeof(update.latest));
    return forever_update_save(path, &update);
}

#endif

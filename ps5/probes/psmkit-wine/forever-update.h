/* The newest release on GitHub: its version is asked for at every start and kept
 * in a file, for a line in the menu also without a network. What is installed is
 * never taken from that file, but asked for again (forever_update_newest). */
#ifndef FOREVER_UPDATE_H
#define FOREVER_UPDATE_H

#include <stdlib.h>
#include "forever-download.h"
#include "forever-setup.h"
#include "../../addon-worker/protocol.h"

#define FOREVER_UPDATE_URL "https://api.github.com/repos/heydoru/ps5-forever/releases/latest"
#define FOREVER_UPDATE_DOWNLOAD_URL "https://github.com/heydoru/ps5-forever/releases/download/"
#define FOREVER_UPDATE_ASSET "PPSA99030.zip"
#define FOREVER_UPDATE_INDEX "PPSA99030.files" /* release/package.py: to download only what changed */
#define FOREVER_UPDATE_MAX_BYTES (2ull << 30)
#define FOREVER_UPDATE_REPLY_BYTES (256 * 1024)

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

struct forever_asset
{
    char sha256[65];
    uint64_t size; /* zero: there is none that can be used */
};

struct forever_release
{
    char version[24];
    struct forever_asset archive; /* without it: nothing to install, only a version */
    struct forever_asset index;
};

static inline int forever_update_is(const char *text, size_t length, const char *name)
{
    return length == strlen(name) && !memcmp(text, name, length);
}

/* The release's own "tag_name" and its one file of each name in GitHub's whole
 * answer: not one in a text, in something else nested, or in an answer that was
 * cut off. */
static inline int forever_update_parse(const char *json, struct forever_release *release)
{
    static const char digest_kind[] = "sha256:";
    static const char *const names[] = {FOREVER_UPDATE_ASSET, FOREVER_UPDATE_INDEX};
    struct forever_release found = {0};
    struct forever_asset asset = {{0}, 0}, *const kept[] = {&found.archive, &found.index};
    int depth = 0, assets = 0, named = -1, count[2] = {0};
    const char *at = json + strspn(json, " \t\r\n");
    if (*at != '{') return EINVAL;
    for (; *at; at++)
    {
        const char *begin = at + 1, *value;
        size_t length, value_length = 0;
        if (*at == '{' || *at == '[')
        {
            if (++depth == 3) named = -1, asset = (struct forever_asset){{0}, 0};
        }
        else if (*at == '}' || *at == ']')
        {
            if (depth == 3 && assets && named >= 0)
            {
                count[named]++;
                *kept[named] = asset;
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
            {
                named = -1;
                for (int i = 0; i < 2; i++) if (forever_update_is(value, value_length, names[i])) named = i;
            }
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
    for (int i = 0; i < 2; i++)
        if (count[i] != 1 || !kept[i]->sha256[0] ||
            kept[i]->size > (i ? AW_INDEX_MAX_BYTES : FOREVER_UPDATE_MAX_BYTES)) kept[i]->size = 0;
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

/* Zero when the index at `path` was made from the ZIP with this hash: the two
 * are uploaded by hand, and that of another build would leave old files. */
static inline int forever_update_index_check(const char *path, const char *sha256)
{
    unsigned char header[AW_INDEX_HEADER_BYTES];
    char hex[65];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t count = fd < 0 ? -1 : read(fd, header, sizeof(header));
    int error = errno;
    if (fd >= 0) close(fd);
    if (count < 0) return error;
    if (count != (ssize_t)sizeof(header)) return EBADMSG;
    for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", header[AW_INDEX_ZIP_HASH + i]);
    return strcmp(hex, sha256) ? EBADMSG : 0;
}

/* Empty without a file, or with one that says something else. */
static inline void forever_update_load(const char *path, char version[24])
{
    char text[64];
    int length = forever_read_file(path, text, sizeof(text));
    version[0] = 0;
    if (length > 0) forever_update_version(text, strcspn(text, "\n"), version);
}

/* Asks GitHub and keeps the version in `path`; without an answer, what is there
 * stays. `download` brings what cancels and observes the request. */
static inline int forever_update_check(const char *path, struct forever_download *download,
                                       struct forever_release *release, const char **step)
{
    struct forever_https http;
    char text[32];
    int result, length;
    if (!(result = forever_https_open(&http, step)))
        result = forever_update_newest(http.tmpl, download, release, step);
    forever_https_close(&http);
    if (result) return result;
    *step = "saving the answer";
    length = snprintf(text, sizeof(text), "%s\n", release->version);
    return forever_write_file(path, text, (size_t)length);
}

#endif

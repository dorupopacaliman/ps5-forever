/* Host behavior tests for Forever's popup state and bounded file operations. */
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "../../title/forever-menu.h"
#include "forever-setup.h"
#include "forever-menu-settings.h"

static int download_syncs, download_renames, download_fail_sync, download_fail_rename;
static int download_test_fsync(int fd)
{
    ++download_syncs;
    if (download_fail_sync) { errno = EIO; return -1; }
    return fsync(fd);
}
static int download_test_rename(const char *from, const char *to)
{
    assert(download_syncs);
    ++download_renames;
    if (download_fail_rename) { errno = EACCES; return -1; }
    return rename(from, to);
}
#define fsync download_test_fsync
#define rename download_test_rename
#include "forever-download.h"
#include "forever-update.h"
#undef rename
#undef fsync

static struct forever_download_info download_info;
static uint64_t download_total, download_length;

static struct
{
    const char *body;
    size_t size, offset, chunk;
    uint64_t length;
    int status, length_type, auto_redirect, request;
    int deleted, canceled, cancel_at_progress, progress_count, percent, read_error;
    struct
    {
        const char *body, *headers;
        uint64_t length;
        int status, eof_error;
    } responses[36];
    int response_count, created, range_calls, resume_logs, wait_count, cancel_backoff;
    uint64_t ranges[36], range_ends[36], hop_lengths[36];
    int hop_logs, hops[36], hop_statuses[36], first_reads, first_results[6];
    char hosts[36][FOREVER_DOWNLOAD_HOST_BYTES], urls[36][512];
    unsigned waits[5];
    char url[512], destination[1024], part[1024];
} download_http;

int sceNetInit(void) { return 0; }
int sceNetPoolCreate(const char *name, int size, int flags)
{
    assert(name && size > 0 && !flags);
    return 1;
}
int sceNetPoolDestroy(int pool) { assert(pool == 1); return 0; }
int sceSslInit(size_t size) { assert(size > 0); return 2; }
int sceSslTerm(int ssl) { assert(ssl == 2); return 0; }
int sceHttp2Init(int pool, int ssl, size_t size, int concurrency)
{
    assert(pool == 1 && ssl == 2 && size > 0 && concurrency == 1);
    return 3;
}
int sceHttp2Term(int http) { assert(http == 3); return 0; }
int sceHttp2CreateTemplate(int http, const char *agent, int version, int flags)
{
    assert(http == 3 && agent && version == 3 && flags == 1);
    return 4;
}
int sceHttp2DeleteTemplate(int tmpl) { assert(tmpl == 4); return 0; }
int sceHttp2SetAutoRedirect(int tmpl, int enabled)
{
    assert(tmpl == 4);
    download_http.auto_redirect = enabled;
    return 0;
}
int sceHttp2SetResolveTimeOut(int tmpl, unsigned timeout)
{
    assert(tmpl == 4 && timeout == 10000000);
    return 0;
}
int sceHttp2SetConnectTimeOut(int tmpl, unsigned timeout)
{
    assert(tmpl == 4 && timeout == 10000000);
    return 0;
}
int sceHttp2SetRecvTimeOut(int tmpl, unsigned timeout)
{
    assert(tmpl == 4 && timeout == 10000000);
    return 0;
}
int sceHttp2CreateRequestWithURL(int tmpl, const char *method, const char *url, uint64_t size)
{
    assert(tmpl == 4 && !strcmp(method, "GET") && !size);
    snprintf(download_http.url, sizeof(download_http.url), "%s", url);
    assert(download_http.created < 36);
    snprintf(download_http.urls[download_http.created], sizeof(download_http.urls[0]), "%s", url);
    if (download_http.response_count)
    {
        unsigned at = (unsigned)download_http.created;
        assert(at < (unsigned)download_http.response_count);
        download_http.body = download_http.responses[at].body;
        download_http.size = strlen(download_http.body);
        download_http.offset = 0;
        download_http.status = download_http.responses[at].status;
        download_http.length = download_http.responses[at].length;
    }
    download_http.created++;
    return 5;
}
int sceHttp2DeleteRequest(int request)
{
    assert(request == 5 && download_http.request == -1);
    download_http.deleted++;
    return 0;
}
int sceHttp2AbortRequest(int request) { assert(request == 5); return 0; }
int sceHttp2AddRequestHeader(int request, const char *name, const char *value, unsigned mode)
{
    unsigned long long offset, end = 0;
    assert(request == 5 && !strcmp(name, "Range") && !mode);
    assert(sscanf(value, "bytes=%llu-%llu", &offset, &end) >= 1);
    assert(download_http.created > 1 || end);
    download_http.ranges[download_http.created - 1] = offset;
    download_http.range_ends[download_http.created - 1] = end;
    download_http.range_calls++;
    return 0;
}
int sceHttp2GetAllResponseHeaders(int request, char **headers, size_t *bytes)
{
    assert(request == 5 && download_http.response_count);
    const char *text = download_http.responses[download_http.created - 1].headers;
    *headers = (char *)text;
    *bytes = text ? strlen(text) + 1 : 0;
    return 0;
}
int sceHttp2SendRequest(int request, const void *body, size_t size)
{
    assert(request == 5 && !body && !size);
    return 0;
}
int sceHttp2GetStatusCode(int request, int *status)
{
    assert(request == 5);
    *status = download_http.status;
    return 0;
}
int sceHttp2GetResponseContentLength(int request, int *type, uint64_t *length)
{
    assert(request == 5);
    *type = download_http.length_type;
    *length = download_http.length;
    return 0;
}
int sceHttp2ReadData(int request, void *data, size_t size)
{
    char previous[16];
    assert(request == 5);
    assert(download_http.status == 200 || download_http.status == 206);
    /* A visible old model survives every in-flight chunk. */
    assert(forever_read_file(download_http.destination, previous, sizeof(previous)) == 3);
    assert(!strcmp(previous, "old"));
    if (download_http.read_error) return download_http.read_error;
    size_t count = download_http.size - download_http.offset;
    if (!count && download_http.response_count)
        return download_http.responses[download_http.created - 1].eof_error;
    if (count > download_http.chunk) count = download_http.chunk;
    assert(count <= size);
    memcpy(data, download_http.body + download_http.offset, count);
    download_http.offset += count;
    return (int)count;
}

static int download_canceled(void *unused)
{
    (void)unused;
    return download_http.canceled;
}
static void download_request(void *unused, int request)
{
    (void)unused;
    download_http.request = request;
}
static void download_progress(void *unused, uint64_t total, uint64_t length)
{
    (void)unused;
    assert(length && total <= length);
    download_http.percent = (int)(100 * total / length);
    download_http.progress_count++;
    if (download_http.cancel_at_progress == download_http.progress_count)
        download_http.canceled = 1;
}

static void download_resumed(void *unused, int attempt, uint64_t offset, int status)
{
    (void)unused;
    assert(attempt == download_http.resume_logs + 2);
    assert(offset == download_http.ranges[download_http.created - 1]);
    assert(status == download_http.status);
    download_http.resume_logs++;
}

static void download_hop(void *unused, int hop, int status, const char *host, uint64_t length)
{
    (void)unused;
    int at = download_http.hop_logs++;
    assert(at < 36 && !strchr(host, '?') && !strchr(host, '/') && !strchr(host, '@'));
    download_http.hops[at] = hop;
    download_http.hop_statuses[at] = status;
    download_http.hop_lengths[at] = length;
    snprintf(download_http.hosts[at], sizeof(download_http.hosts[at]), "%s", host);
}

static void download_first_read(void *unused, int result)
{
    (void)unused;
    assert(download_http.first_reads < 6);
    download_http.first_results[download_http.first_reads++] = result;
}

static void download_wait(void *unused, unsigned milliseconds)
{
    (void)unused;
    assert(download_http.wait_count < 5);
    download_http.waits[download_http.wait_count++] = milliseconds;
    if (download_http.cancel_backoff) download_http.canceled = 1;
}

static char root[256];

static void make_path(char *out, size_t size, const char *relative)
{
    assert(snprintf(out, size, "%s/%s", root, relative) > 0);
}

static void put(const char *relative, const char *text)
{
    char name[1024], *slash;
    make_path(name, sizeof(name), relative);
    slash = strrchr(name, '/');
    assert(slash);
    *slash = 0;
    assert(!forever_mkdirs(name));
    *slash = '/';
    assert(!forever_write_file(name, text, strlen(text)));
}

static int text_is(const char *relative, const char *expected)
{
    char name[1024], text[16384];
    make_path(name, sizeof(name), relative);
    return forever_read_file(name, text, sizeof(text)) >= 0 && !strcmp(text, expected);
}

static struct forever_download download_case(const char *body)
{
    memset(&download_http, 0, sizeof(download_http));
    download_syncs = download_renames = download_fail_sync = download_fail_rename = 0;
    download_http.body = body;
    download_http.size = strlen(body);
    download_http.chunk = 1;
    download_http.length = 3;
    download_http.status = 200;
    make_path(download_http.destination, sizeof(download_http.destination), "download/model");
    make_path(download_http.part, sizeof(download_http.part), "download/model.part");
    put("download/model", "old");
    return (struct forever_download){
        .url = FOREVER_VOICE_MODEL_URL, .part = download_http.part,
        .destination = download_http.destination, .size = 3,
        .sha256 = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
        .canceled = download_canceled, .request = download_request,
        .progress = download_progress, .resumed = download_resumed,
        .wait = download_wait, .info = &download_info,
        .hop = download_hop, .first_read = download_first_read};
}

static int download_run(struct forever_download *download, const char **step)
{
    struct forever_https http;
    download_total = download_length = 0;
    assert(!forever_https_open(&http, step));
    assert(download_http.auto_redirect == 0);
    int result = forever_download_run(http.tmpl, download, step, &download_total, &download_length);
    forever_https_close(&http);
    assert(access(download_http.part, F_OK) && errno == ENOENT);
    return result;
}

static void test_voice_download(void)
{
    const char *step;
    struct forever_download download = download_case("abc");
    assert(FOREVER_VOICE_MODEL_BYTES == 574041195);
    assert(!strcmp(FOREVER_VOICE_MODEL_SHA256,
        "394221709cd5ad1f40c46e6031ca61bce88931e6e088c188294c6d5a55ffa7e2"));
    assert(!strcmp(FOREVER_VOICE_MODEL_URL,
        "https://huggingface.co/ggerganov/whisper.cpp/resolve/"
        "5359861c739e955e79d9a303bcbc70fb988958b1/ggml-large-v3-turbo-q5_0.bin"));
    assert(!strcmp(FOREVER_VOICE_MODEL_PATH, "/data/forever/voice/ggml-large-v3-turbo-q5_0.bin"));
    assert(!strcmp(FOREVER_VOICE_PREVIOUS_MODEL_PATH, "/data/forever/voice/ggml-small-q5_1.bin") &&
           FOREVER_VOICE_PREVIOUS_MODEL_BYTES == 190085487 &&
           strcmp(FOREVER_VOICE_PREVIOUS_MODEL_PATH, FOREVER_VOICE_MODEL_PATH));
    assert(strlen(FOREVER_MENU_VOICE_UPDATE_TEXT) < FOREVER_MENU_STATUS_BYTES);
    assert(!download_run(&download, &step));
    assert(!strcmp(download_http.url, FOREVER_VOICE_MODEL_URL));
    assert(download_http.deleted == 1 && download_http.percent == 100 &&
           download_http.progress_count == 4);
    assert(download_syncs == 1 && download_renames == 1 && text_is("download/model", "abc"));

    download = download_case("abc");
    download_http.length_type = 1; /* chunked response still checks the pinned size */
    download_http.length = UINT64_MAX;
    assert(!download_run(&download, &step));
    assert(text_is("download/model", "abc"));

    download = download_case("abc");
    download_http.length = 2;
    assert(download_run(&download, &step) == EINVAL);
    assert(!strcmp(step, "announced length mismatch") && text_is("download/model", "old"));

    download = download_case("ab");
    assert(download_run(&download, &step) == EINVAL);
    assert(!strcmp(step, "download length mismatch") && text_is("download/model", "old"));

    download = download_case("abcd");
    assert(download_run(&download, &step) == EINVAL);
    assert(!strcmp(step, "download exceeds expected length") && text_is("download/model", "old"));

    download = download_case("abd");
    assert(download_run(&download, &step) == EINVAL);
    assert(!strcmp(step, "SHA-256 mismatch") && text_is("download/model", "old"));
    assert(!download_syncs && !download_renames);

    download = download_case("abc");
    download_http.status = 404;
    assert(download_run(&download, &step) == 404 && text_is("download/model", "old"));

    download = download_case("abc");
    download_http.read_error = -1234;
    assert(download_run(&download, &step) == -1234 && text_is("download/model", "old"));

    download = download_case("abc");
    download_http.cancel_at_progress = 2;
    assert(download_run(&download, &step) == ECANCELED && text_is("download/model", "old"));
    assert(download_http.deleted == 1 && !download_renames);

    download = download_case("abc");
    download_http.canceled = 1;
    assert(download_run(&download, &step) == ECANCELED && !download_http.deleted);

    download = download_case("abc");
    download_fail_sync = 1;
    assert(download_run(&download, &step) == EIO && !download_renames);
    assert(text_is("download/model", "old"));

    download = download_case("abc");
    download_fail_rename = 1;
    assert(download_run(&download, &step) == EACCES && text_is("download/model", "old"));

    download = download_case("abc");
    download.url = "http://huggingface.co/model";
    assert(download_run(&download, &step) == EINVAL && !download_http.deleted);

    /* The installer uses this same stream, retaining its bounded MZ check. */
    download = download_case("MZabc");
    download_http.length = 5;
    download.size = 0;
    download.cap = 256u * 1024u * 1024u;
    download.sha256 = NULL;
    download.mz = 1;
    assert(!download_run(&download, &step) && text_is("download/model", "MZabc"));
    download = download_case("abc");
    download.size = 0;
    download.cap = 3;
    download.sha256 = NULL;
    download.mz = 1;
    assert(download_run(&download, &step) == EINVAL && text_is("download/model", "old"));
}

static void test_voice_resume(void)
{
    static const char range_two[] = "HTTP/2 206\r\nContent-Range: bytes 2-2/3\r\n";
    static const char range_one[] = "content-range: bytes 1-2/3\r\n";
    struct forever_download download = download_case("ab");
    const char *step;
    download.resume = 1;
    download_http.response_count = 2;
    download_http.responses[0].body = "ab";
    download_http.responses[0].status = 200;
    download_http.responses[0].length = 3;
    download_http.responses[1].body = "c";
    download_http.responses[1].status = 206;
    download_http.responses[1].length = 1;
    download_http.responses[1].headers = range_two;
    assert(!download_run(&download, &step) && text_is("download/model", "abc"));
    assert(download_http.created == 2 && download_http.range_calls == 1);
    assert(download_http.ranges[1] == 2 && download_http.resume_logs == 1);
    assert(download_http.wait_count == 1 && download_http.waits[0] == 1000);
    assert(download_info.attempt == 2 && download_info.status == 206 && download_total == 3);

    /* A transient failure on the first read has the same bounded retry path. */
    download = download_case("");
    download.resume = 1;
    download_http.response_count = 2;
    download_http.responses[0].body = "";
    download_http.responses[0].status = 200;
    download_http.responses[0].length = 3;
    download_http.responses[0].eof_error = -1234;
    download_http.responses[1].body = "abc";
    download_http.responses[1].status = 200;
    download_http.responses[1].length = 3;
    assert(!download_run(&download, &step) && text_is("download/model", "abc"));
    assert(download_http.created == 2 && !download_http.range_calls && download_http.resume_logs == 1);
    assert(download_http.first_reads == 2 && download_http.first_results[0] == -1234 &&
           download_http.first_results[1] == 1);

    /* A read/receive error after progress uses the same append-only SHA. */
    download = download_case("a");
    download.resume = 1;
    download_http.response_count = 2;
    download_http.responses[0].body = "a";
    download_http.responses[0].status = 200;
    download_http.responses[0].length = 3;
    download_http.responses[0].eof_error = -1234;
    download_http.responses[1].body = "bc";
    download_http.responses[1].status = 206;
    download_http.responses[1].length = 2;
    download_http.responses[1].headers = range_one;
    assert(!download_run(&download, &step) && text_is("download/model", "abc"));
    assert(download_http.ranges[1] == 1);

    /* A server ignoring Range sends 200: truncate and reset SHA before retry. */
    download = download_case("ab");
    download.resume = 1;
    download_http.response_count = 2;
    download_http.responses[0].body = "ab";
    download_http.responses[0].status = 200;
    download_http.responses[0].length = 3;
    download_http.responses[1].body = "abc";
    download_http.responses[1].status = 200;
    download_http.responses[1].length = 3;
    assert(!download_run(&download, &step) && text_is("download/model", "abc"));
    assert(download_http.ranges[1] == 2 && download_info.status == 200);

    download = download_case("ab");
    download.resume = 1;
    download_http.response_count = 2;
    download_http.responses[0].body = "ab";
    download_http.responses[0].status = 200;
    download_http.responses[0].length = 3;
    download_http.responses[1].body = "c";
    download_http.responses[1].status = 206;
    download_http.responses[1].length = 1;
    download_http.responses[1].headers = range_one; /* starts at 1, requested 2 */
    assert(download_run(&download, &step) == EINVAL);
    assert(!strcmp(step, "invalid Content-Range") && text_is("download/model", "old"));
    assert(download_http.created == 2 && !download_renames);

    download = download_case("a");
    download.resume = 1;
    download_http.response_count = 6;
    for (int i = 0; i < 6; i++)
    {
        download_http.responses[i].body = i ? "" : "a";
        download_http.responses[i].status = i ? 206 : 200;
        download_http.responses[i].length = i ? 2 : 3;
        download_http.responses[i].headers = range_one;
    }
    assert(download_run(&download, &step) == EINVAL && text_is("download/model", "old"));
    assert(!strcmp(step, "download length mismatch"));
    assert(download_http.created == 6 && download_http.deleted == 6 &&
           download_http.range_calls == 5 && download_http.resume_logs == 5);
    assert(download_info.attempt == 6 && download_info.status == 206 &&
           download_total == 1 && download_length == 2);
    assert(download_http.wait_count == 5 && download_http.waits[0] == 1000 &&
           download_http.waits[1] == 2000 && download_http.waits[2] == 4000 &&
           download_http.waits[3] == 8000 && download_http.waits[4] == 8000);

    download = download_case("a");
    download.resume = 1;
    download_http.cancel_backoff = 1;
    assert(download_run(&download, &step) == ECANCELED);
    assert(!strcmp(step, "canceled") && text_is("download/model", "old"));
    assert(download_http.created == 1 && download_http.deleted == 1 &&
           download_http.wait_count == 1 && !download_http.range_calls);

    assert(!forever_download_content_range("Content-Range: bytes 2-2/*\r\n", 28, 2, 3, 3));
    static const char *const bad_ranges[] = {
        "Content-Length: 1\r\n",
        "Content-Range: bytes 1-2/3\r\n",
        "Content-Range: bytes 2-1/3\r\n",
        "Content-Range: bytes 2-2/4\r\n",
        "Content-Range: bytes 2-2/99999999999999999999999999999999999999\r\n",
        "Content-Range: bytes 2-2/3\r\nContent-Range: bytes 2-2/3\r\n",
        "Content-Range: bytes 2-2/3junk\r\n",
    };
    for (size_t i = 0; i < sizeof(bad_ranges) / sizeof(bad_ranges[0]); i++)
        assert(forever_download_content_range(bad_ranges[i], strlen(bad_ranges[i]), 2, 3, 3) == EINVAL);
}

static void redirect_response(int at, int status, const char *location)
{
    assert(at >= 0 && at < 36);
    download_http.responses[at].body = "redirect body must never enter the staged file";
    download_http.responses[at].status = status;
    download_http.responses[at].length = 1169;
    download_http.responses[at].headers = location;
}

static void test_download_redirects(void)
{
    const char *step;
    struct forever_download download = download_case("abc");
    download_http.response_count = 3;
    redirect_response(0, 302, "HTTP/2 302\r\nlOcAtIoN:\t https://cdn.example/model?signature=not-for-logs \r\n");
    redirect_response(1, 307, "Location: /final.bin?signature=also-not-for-logs\r\n");
    download_http.responses[2].body = "abc";
    download_http.responses[2].status = 200;
    download_http.responses[2].length = 3;
    assert(!download_run(&download, &step) && text_is("download/model", "abc"));
    assert(download_http.created == 3 && download_http.deleted == 3 && download_http.hop_logs == 3);
    assert(!strcmp(download_http.urls[0], FOREVER_VOICE_MODEL_URL));
    assert(!strcmp(download_http.urls[1], "https://cdn.example/model?signature=not-for-logs"));
    assert(!strcmp(download_http.urls[2], "https://cdn.example/final.bin?signature=also-not-for-logs"));
    assert(!strcmp(download_http.hosts[0], "huggingface.co") &&
           !strcmp(download_http.hosts[1], "cdn.example") &&
           !strcmp(download_http.hosts[2], "cdn.example"));
    assert(download_http.hops[0] == 0 && download_http.hops[2] == 2 &&
           download_http.hop_statuses[0] == 302 && download_http.hop_lengths[0] == 1169);
    assert(download_http.first_reads == 1 && download_http.first_results[0] == 1);

    /* The installer uses the same chain, including 303 as another fresh GET. */
    download = download_case("MZabc");
    download.url = "https://installer.example/Live/Setup.exe";
    download.size = 0;
    download.cap = 256u * 1024u * 1024u;
    download.sha256 = NULL;
    download.mz = 1;
    download_http.response_count = 3;
    redirect_response(0, 301, "Location: https://installer-cdn.example/Live/Setup.exe\r\n");
    redirect_response(1, 303, "Location: final.exe\r\n");
    download_http.responses[2].body = "MZabc";
    download_http.responses[2].status = 200;
    download_http.responses[2].length = 5;
    assert(!download_run(&download, &step) && text_is("download/model", "MZabc"));
    assert(!strcmp(download_http.urls[2], "https://installer-cdn.example/Live/final.exe"));
    assert(download_http.created == 3 && !download_http.range_calls);

    /* Resume re-resolves the pinned URL, then applies Range to every new hop. */
    download = download_case("ab");
    download.resume = 1;
    download_http.response_count = 4;
    redirect_response(0, 302, "Location: https://cdn.example/expired-soon?signature=old\r\n");
    download_http.responses[1].body = "ab";
    download_http.responses[1].status = 200;
    download_http.responses[1].length = 3;
    redirect_response(2, 308, "Location: https://cdn.example/refreshed?signature=new\r\n");
    download_http.responses[3].body = "c";
    download_http.responses[3].status = 206;
    download_http.responses[3].length = 1;
    download_http.responses[3].headers = "Content-Range: bytes 2-2/3\r\n";
    assert(!download_run(&download, &step) && text_is("download/model", "abc"));
    assert(!strcmp(download_http.urls[0], FOREVER_VOICE_MODEL_URL) &&
           !strcmp(download_http.urls[2], FOREVER_VOICE_MODEL_URL));
    assert(download_http.range_calls == 2 && download_http.ranges[2] == 2 &&
           download_http.ranges[3] == 2 && download_http.resume_logs == 1);
    assert(download_http.hops[2] == 0 && download_http.first_reads == 2);

    download = download_case("abc");
    download_http.response_count = 6;
    for (int i = 0; i < 5; i++) redirect_response(i, 302, "Location: /again\r\n");
    download_http.responses[5].body = "abc";
    download_http.responses[5].status = 200;
    download_http.responses[5].length = 3;
    assert(!download_run(&download, &step) && download_http.created == 6);

    download = download_case("abc");
    download_http.response_count = 6;
    for (int i = 0; i < 6; i++) redirect_response(i, 302, "Location: /again\r\n");
    assert(download_run(&download, &step) == ELOOP && !strcmp(step, "redirect hop limit"));
    assert(download_http.created == 6 && download_http.deleted == 6 &&
           !download_http.first_reads && text_is("download/model", "old"));

    static const char *const bad_locations[] = {
        "Content-Length: 1169\r\n", "Location:\t \r\n",
        "Location: http://insecure.example/model\r\n",
        "Location: https://user:secret@cdn.example/model\r\n",
        "Location: https://cdn.example/path\r\nLocation: /second\r\n",
    };
    for (size_t i = 0; i < sizeof(bad_locations) / sizeof(bad_locations[0]); i++)
    {
        download = download_case("abc");
        download_http.response_count = 1;
        redirect_response(0, 302, bad_locations[i]);
        assert(download_run(&download, &step) == EINVAL);
        assert(!strcmp(step, "invalid redirect Location") && !download_http.first_reads);
        assert(text_is("download/model", "old"));
    }

    char url[FOREVER_DOWNLOAD_URL_BYTES], host[FOREVER_DOWNLOAD_HOST_BYTES];
    size_t origin;
    static const char absolute[] = "LOCATION: https://cdn.example/model?secret=query\r\n";
    assert(!forever_download_location(absolute, sizeof(absolute) - 1,
                                     FOREVER_VOICE_MODEL_URL, url));
    assert(!strcmp(url, "https://cdn.example/model?secret=query"));
    assert(!forever_download_host(url, host, &origin) && !strcmp(host, "cdn.example"));
    static const char relative[] = "Location: model.bin\r\n";
    assert(!forever_download_location(relative, sizeof(relative) - 1,
                                     "https://cdn.example/old/path?secret=query", url));
    assert(!strcmp(url, "https://cdn.example/old/model.bin"));
    static const char network_path[] = "Location: //other.example/new\r\n";
    assert(!forever_download_location(network_path, sizeof(network_path) - 1,
                                     FOREVER_VOICE_MODEL_URL, url));
    assert(!strcmp(url, "https://other.example/new"));
    static const struct { const char *reference, *expected; } relatives[] = {
        {"../final.bin?new=1", "https://cdn.example/a/final.bin?new=1"},
        {"../../final.bin", "https://cdn.example/final.bin"},
        {"./final.bin", "https://cdn.example/a/b/final.bin"},
        {"/root/../final.bin", "https://cdn.example/final.bin"},
        {"?new=1", "https://cdn.example/a/b/old?new=1"},
        {"#new", "https://cdn.example/a/b/old?old=1#new"},
        {".", "https://cdn.example/a/b/"},
        {"..", "https://cdn.example/a/"},
    };
    for (size_t i = 0; i < sizeof(relatives) / sizeof(relatives[0]); i++)
    {
        char header[128];
        int count = snprintf(header, sizeof(header), "Location: %s\r\n", relatives[i].reference);
        assert(count > 0 && (size_t)count < sizeof(header));
        assert(!forever_download_location(header, (size_t)count,
                                         "https://cdn.example/a/b/old?old=1#old", url));
        assert(!strcmp(url, relatives[i].expected));
    }
    char overlong[FOREVER_DOWNLOAD_URL_BYTES + 32];
    memcpy(overlong, "Location: https://cdn.example/", 29);
    memset(overlong + 29, 'x', sizeof(overlong) - 30);
    overlong[sizeof(overlong) - 1] = 0;
    assert(forever_download_location(overlong, sizeof(overlong),
                                    FOREVER_VOICE_MODEL_URL, url) == EINVAL);
}

static void answer_with(int at, const char *body, int status, const char *headers)
{
    download_http.responses[at].body = body;
    download_http.responses[at].status = status;
    download_http.responses[at].length = strlen(body);
    download_http.responses[at].headers = headers;
}

/* Parts of a file: "abc" is at 1000 of 5000 bytes. */
static void test_download_parts(void)
{
    static const char found[] = "Location: https://cdn.example/file?good-for=minutes\r\n";
    static const char all_of_it[] = "Content-Range: bytes 1000-1002/5000\r\n";
    char resolved[FOREVER_DOWNLOAD_URL_BYTES] = "";
    const char *step;
    struct forever_download part, download = download_case("");
    memset(&download_info, 0, sizeof(download_info));
    download.resume = 1;
    download.offset = 1000;
    download.whole = 5000;
    download.resumed = NULL; /* it counts from the start of the part */
    download.resolved = resolved;
    part = download;
    download_http.response_count = 2;
    redirect_response(0, 302, found);
    answer_with(1, "abc", 206, all_of_it);
    assert(!download_run(&download, &step) && text_is("download/model", "abc"));
    assert(download_http.range_calls == 2 && download_http.ranges[0] == 1000 && download_http.ranges[1] == 1000);
    assert(download_http.range_ends[1] == 1002 && !strcmp(resolved, "https://cdn.example/file?good-for=minutes"));
    assert(download_info.requests == 2 && download_info.bytes == 3);

    /* The next part goes there at once; the rest of it after a break as well. */
    download_case("");
    download = part;
    download_http.response_count = 2;
    answer_with(0, "a", 206, all_of_it);
    download_http.responses[0].length = 3; /* the break */
    answer_with(1, "bc", 206, "Content-Range: bytes 1001-1002/5000\r\n");
    assert(!download_run(&download, &step) && text_is("download/model", "abc"));
    assert(!strcmp(download_http.urls[0], resolved) && !strcmp(download_http.urls[1], resolved));
    assert(download_http.ranges[1] == 1001 && download_http.range_ends[1] == 1002);
    assert(download_info.requests == 4 && download_info.bytes == 6);

    /* It is not good any more: asked for again, once, and without a wait. */
    download_case("");
    download = part;
    download_http.response_count = 3;
    answer_with(0, "expired", 403, NULL);
    redirect_response(1, 302, "Location: https://cdn.example/file?new\r\n");
    answer_with(2, "abc", 206, all_of_it);
    assert(!download_run(&download, &step) && text_is("download/model", "abc"));
    assert(!strcmp(download_http.urls[1], FOREVER_VOICE_MODEL_URL) && !download_http.wait_count);
    assert(!strcmp(resolved, "https://cdn.example/file?new") && download_info.attempt == 1);
    download_case("");
    download = part;
    download_http.response_count = 2;
    answer_with(0, "expired", 403, NULL);
    answer_with(1, "gone", 404, NULL);
    assert(download_run(&download, &step) == 404 && !resolved[0] && text_is("download/model", "old"));

    /* The whole file, another part, or a part of another file is never taken. */
    static const struct { const char *body, *headers; int status; } wrong[] = {
        {"abc", all_of_it, 200}, {"abc", "Content-Range: bytes 1001-1003/5000\r\n", 206},
        {"abc", "Content-Range: bytes 1000-1003/5000\r\n", 206},
        {"abc", "Content-Range: bytes 1000-1002/*\r\n", 206}, {"abc", "Content-Range: bytes 1000-1002/5001\r\n", 206}, {"abc", "", 206}, {"abd", all_of_it, 206}};
    for (size_t i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++)
    {
        download_case("");
        download = part;
        download_http.response_count = 1;
        answer_with(0, wrong[i].body, wrong[i].status, wrong[i].headers);
        assert(download_run(&download, &step) && text_is("download/model", "old"));
    }
    /* Outside of the file: not even asked for. */
    static const uint64_t outside[][2] = {{4998, 3}, {5000, 3}, {UINT64_MAX, 3}, {0, 0}};
    for (size_t i = 0; i < sizeof(outside) / sizeof(outside[0]); i++)
    {
        download_case("");
        download = part;
        download.offset = outside[i][0];
        download.size = outside[i][1];
        assert(download_run(&download, &step) == EINVAL && !download_http.created);
    }
}

static void test_mouse_scroll_menu(void)
{
    static struct forever_menu_state menu;
    struct forever_menu_values values = {FOREVER_FG_ON, 1, 0, 0, 0, 0, 1, 0, "", 0};
    struct forever_menu_result result;
    char text[FOREVER_MENU_TEXT_BYTES];
    forever_menu_init(&menu);
    forever_menu_open(&menu, &values);
    forever_menu_render(&menu, text, sizeof(text));
    const char *hud = strstr(text, "Performance overlay\tOff");
    const char *mouse = strstr(text, "Invert mouse scroll\tOff");
    const char *voice = strstr(text, "Voice-to-Text\tOff");
    assert(hud && mouse && voice && hud < mouse && mouse < voice);
    assert(FOREVER_MENU_LINE_INVERT_SCROLL == FOREVER_MENU_LINE_HUD + 1);
    assert(FOREVER_MENU_LINE_TOUCHPAD_MOUSE == FOREVER_MENU_LINE_INVERT_SCROLL + 1);
    assert(FOREVER_MENU_LINE_VOICE == FOREVER_MENU_LINE_TOUCHPAD_MOUSE + 1);
    result = forever_menu_click_line(&menu, FOREVER_MENU_LINE_INVERT_SCROLL, -1);
    assert(result.command == FOREVER_MENU_COMMAND_SET_INVERT_SCROLL && result.enabled);
    assert(!menu.values.invert_scroll); /* commit only after a successful save */
    forever_menu_status(&menu, "Could not save the setting (error 13).");
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "Invert mouse scroll\tOff") && strstr(text, "error 13"));
    forever_menu_commit(&menu, result.command, result.enabled);
    assert(menu.values.invert_scroll && !menu.status[0]);
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "Invert mouse scroll\tOn"));
    result = forever_menu_select(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_SET_INVERT_SCROLL && !result.enabled);
    forever_menu_commit(&menu, result.command, result.enabled);
    assert(!menu.values.invert_scroll);
    forever_menu_move(&menu, -1);
    assert(menu.selected == FOREVER_MENU_HUD);
    forever_menu_move(&menu, 1);
    assert(menu.selected == FOREVER_MENU_INVERT_SCROLL);
    forever_menu_move(&menu, 1);
    assert(menu.selected == FOREVER_MENU_TOUCHPAD_MOUSE);
    forever_menu_move(&menu, 1);
    assert(menu.selected == FOREVER_MENU_VOICE);
}

static void test_autostart_menu(void)
{
    static struct forever_menu_state menu;
    struct forever_menu_values values = {FOREVER_FG_ON, 1, 0, 1, 0, 0, 1, 0, "", 0};
    static const struct { unsigned installed; int from, to; const char *shown; } steps[] = {
        {2, 0, 1, "WoW Forever"}, {2, 1, 0, "Off"}, {62, 1, 2, "WoW Retail"}, {62, 2, 3, "WoW Classic"},
        {62, 3, 4, "WoW Classic Era"}, {62, 4, 5, "WoW Anniversary"}, {62, 5, 0, "Off"},
        {18, 1, 4, "WoW Classic Era"}, {16, 0, 4, "WoW Classic Era"}, /* another, without Forever */
        {2, 4, 0, "Off"}, {16, 1, 4, "WoW Classic Era"}, {0, 1, 0, "Off"}, /* the chosen one was removed */
    };
    static const char label[] = "Start WoW automatically\t";
    char text[FOREVER_MENU_TEXT_BYTES], path[1024], shown[96];
    int line = 0, version = 1;
    forever_menu_init(&menu);
    forever_menu_open(&menu, &values);
    forever_menu_render(&menu, text, sizeof(text));
    const char *row = strstr(text, label);
    assert(row && !strncmp(row + sizeof(label) - 1, "Off\n", 4));
    for (const char *at = text; at < row; at++) line += *at == '\n';
    assert(line == FOREVER_MENU_LINE_AUTOSTART);
    /* Nothing that it could start: says so, and there is nothing to save. */
    assert(forever_menu_click_line(&menu, line, -1).command == FOREVER_MENU_COMMAND_NONE);
    assert(strstr(menu.status, "installed"));
    for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); i++)
    {
        values.autostart = steps[i].from;
        values.autostart_installed = steps[i].installed;
        forever_menu_open(&menu, &values);
        forever_menu_render(&menu, text, sizeof(text));
        assert(!strstr(text, "Not installed") == (!steps[i].from || steps[i].installed & 1u << steps[i].from));
        struct forever_menu_result result = forever_menu_click_line(&menu, line, -1);
        assert(result.command == FOREVER_MENU_COMMAND_SET_AUTOSTART && result.enabled == steps[i].to);
        assert(menu.values.autostart == steps[i].from); /* commit only after a successful save */
        forever_menu_commit(&menu, result.command, result.enabled);
        forever_menu_render(&menu, text, sizeof(text));
        snprintf(shown, sizeof(shown), "%s%s\n", label, steps[i].shown);
        assert(strstr(text, shown));
    }
    /* Off without a file, and after one that is damaged or not known. */
    make_path(path, sizeof(path), "switches/drive_c/wineps5-autostart.txt");
    assert(!forever_menu_read_autostart(path, &version) && !version);
    for (int i = 0; i < WOW_AUTOSTARTS; i++)
    {
        assert(!forever_menu_rewrite_value(path, "wow", wow_autostarts[i].uid));
        assert(!forever_menu_read_autostart(path, &version) && version == i + 1);
    }
    assert(!forever_menu_rewrite_value(path, "wow", "off"));
    assert(!forever_menu_read_autostart(path, &version) && !version);
    put("switches/drive_c/wineps5-autostart.txt", "wow=on\n");
    assert(!forever_menu_read_autostart(path, &version) && !version);
    put("switches/drive_c/wineps5-autostart.txt", "wow=wow_ptr\n");
    assert(forever_menu_read_autostart(path, &version) == -EINVAL && !version);
    put("switches/drive_c/wineps5-autostart.txt", "wow=wowf wow=wow\n");
    assert(forever_menu_read_autostart(path, &version) == -EINVAL && !version);
}

static void test_touchpad_mouse_menu(void)
{
    static struct forever_menu_state menu;
    struct forever_menu_values values = {FOREVER_FG_ON, 1, 0, 1, 0, 0, 1, 0, "", 0};
    struct forever_menu_result result;
    char text[FOREVER_MENU_TEXT_BYTES];
    forever_menu_init(&menu);
    forever_menu_open(&menu, &values);
    forever_menu_render(&menu, text, sizeof(text));
    const char *scroll = strstr(text, "Invert mouse scroll\tOn");
    const char *touchpad = strstr(text, "Touchpad mouse in WoW\tOn");
    const char *voice = strstr(text, "Voice-to-Text\tOff");
    assert(scroll && touchpad && voice && scroll < touchpad && touchpad < voice);
    /* Rendered rows: title 0, rule 1, then one row per line constant. */
    unsigned line = 0;
    for (const char *at = text; at < touchpad; at++) line += *at == '\n';
    assert(line == FOREVER_MENU_LINE_TOUCHPAD_MOUSE);
    assert(!strstr(text, "Controller in WoW") && !strstr(text, "XInput"));
    assert(forever_menu_click_line(&menu, FOREVER_MENU_LINE_TOUCHPAD_MOUSE, -1).command == FOREVER_MENU_COMMAND_SET_TOUCHPAD_MOUSE);
    line = 0;
    for (const char *at = text; at < strstr(text, "Exit Battle.net"); at++) line += *at == '\n';
    assert(line == FOREVER_MENU_LINE_EXIT);
    result = forever_menu_click_line(&menu, FOREVER_MENU_LINE_TOUCHPAD_MOUSE, -1);
    assert(menu.selected == FOREVER_MENU_TOUCHPAD_MOUSE);
    assert(result.command == FOREVER_MENU_COMMAND_SET_TOUCHPAD_MOUSE && !result.enabled);
    assert(menu.values.touchpad_mouse); /* commit only after a successful save */
    forever_menu_commit(&menu, result.command, result.enabled);
    forever_menu_render(&menu, text, sizeof(text));
    assert(!menu.values.touchpad_mouse && strstr(text, "Touchpad mouse in WoW\tOff"));
    assert(menu.values.invert_scroll); /* the two mouse switches never alias */
    result = forever_menu_select(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_SET_TOUCHPAD_MOUSE && result.enabled);
    forever_menu_commit(&menu, result.command, result.enabled);
    assert(menu.values.touchpad_mouse);
    assert(forever_menu_click_line(&menu, FOREVER_MENU_LINE_ADDONS, -1).command == FOREVER_MENU_COMMAND_ADDONS_OPEN);
}

static void test_voice_menu(void)
{
    static struct forever_menu_state menu;
    struct forever_menu_values values = {FOREVER_FG_ON, 1, 0, 0, 0, 0, 1, 0, "", 0};
    struct forever_menu_result result;
    char text[FOREVER_MENU_TEXT_BYTES];
    forever_menu_init(&menu);
    forever_menu_open(&menu, &values);
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "Voice-to-Text\tOff"));
    assert(!strstr(text, "Proximity") && !strstr(text, "oming later"));
    result = forever_menu_click_line(&menu, FOREVER_MENU_LINE_VOICE, -1);
    assert(result.command == FOREVER_MENU_COMMAND_SET_VOICE && result.enabled);
    assert(!menu.values.voice); /* no optimistic on before the verified download */
    menu.voice_downloading = 1;
    forever_menu_status(&menu, "Downloading voice model\xe2\x80\xa6 37%");
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "Downloading voice model\xe2\x80\xa6 37%"));
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_NONE);
    assert(forever_menu_click_line(&menu, FOREVER_MENU_LINE_REINSTALL, -1).command ==
           FOREVER_MENU_COMMAND_NONE && menu.page == FOREVER_MENU_MAIN);
    assert(forever_menu_back(&menu).command == FOREVER_MENU_COMMAND_CLOSE);
    menu.voice_downloading = 0;
    forever_menu_commit(&menu, FOREVER_MENU_COMMAND_SET_VOICE, 1);
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "Voice-to-Text\tOn"));
    result = forever_menu_click_line(&menu, FOREVER_MENU_LINE_VOICE, -1);
    assert(result.command == FOREVER_MENU_COMMAND_SET_VOICE && !result.enabled);
    forever_menu_commit(&menu, result.command, result.enabled);
    assert(!menu.values.voice);
    forever_menu_status(&menu, "Voice model failed: voice model SHA-256 mismatch (0x16). Voice-to-Text is off.");
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "SHA-256 mismatch") && strstr(text, "Voice-to-Text is off."));
    forever_menu_move(&menu, 1);
    assert(menu.selected == FOREVER_MENU_VOICE_LANGUAGE);
    forever_menu_move(&menu, 1);
    assert(menu.selected == FOREVER_MENU_AUTOSTART);
    forever_menu_move(&menu, 1);
    assert(menu.selected == FOREVER_MENU_RESET_SETTINGS);
    forever_menu_close(&menu);
    forever_menu_open(&menu, &values);
    assert(!menu.voice_downloading && !menu.status[0]);
}

static void test_voice_language_menu(void)
{
    static struct forever_menu_state menu;
    struct forever_menu_values values = {FOREVER_FG_ON, 1, 0, 0, 1, 0, 1, 0, "", 0};
    struct forever_menu_result result;
    char text[FOREVER_MENU_TEXT_BYTES];
    forever_menu_init(&menu);
    forever_menu_open(&menu, &values);
    forever_menu_render(&menu, text, sizeof(text));
    const char *voice = strstr(text, "Voice-to-Text\tOn"), *language = strstr(text, "Voice language\tAuto");
    const char *addons = strstr(text, "Addons\tManage\n ----");
    assert(voice && language && addons && addons < voice && voice < language);
    assert(FOREVER_MENU_LINE_VOICE_LANGUAGE == FOREVER_MENU_LINE_VOICE + 1);
    /* Addons comes first, with a rule before the settings. */
    assert(FOREVER_MENU_LINE_FRAME_GENERATION == FOREVER_MENU_LINE_ADDONS + 2);
    assert(!strstr(text, "...") && !strstr(text, "\xe2\x80\xa6") && !strstr(text, "Add-on"));
    /* Rendered rows: title 0, rule 1, then one row per line constant. */
    unsigned line = 0;
    for (const char *at = text; at < language; at++) line += *at == '\n';
    assert(line == FOREVER_MENU_LINE_VOICE_LANGUAGE);
    line = 0;
    for (const char *at = text; at < strstr(text, "Exit Battle.net"); at++) line += *at == '\n';
    assert(line == FOREVER_MENU_LINE_EXIT);
    result = forever_menu_click_line(&menu, FOREVER_MENU_LINE_VOICE_LANGUAGE, -1);
    assert(result.command == FOREVER_MENU_COMMAND_SET_VOICE_LANGUAGE && result.enabled);
    assert(!menu.values.voice_english); /* commit only after a successful save */
    forever_menu_commit(&menu, result.command, result.enabled);
    forever_menu_render(&menu, text, sizeof(text));
    assert(menu.values.voice_english && strstr(text, "Voice language\tEnglish"));
    result = forever_menu_select(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_SET_VOICE_LANGUAGE && !result.enabled);
    menu.voice_downloading = 1; /* like every setting, waits for the model download */
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_NONE);
    menu.voice_downloading = 0;
    forever_menu_move(&menu, -1);
    assert(menu.selected == FOREVER_MENU_VOICE);
    assert(forever_menu_click_line(&menu, FOREVER_MENU_LINE_ADDONS, -1).command == FOREVER_MENU_COMMAND_ADDONS_OPEN);
}

static void test_key_rewrite(void)
{
    char path[1024], fg[1024], hdr[1024], hud[1024], mouse[1024], voice[1024];
    int enabled = -1, hdr_enabled = -1, hud_enabled = -1, invert_scroll = -1, voice_enabled = -1;
    enum forever_frame_generation fg_mode = FOREVER_FG_OFF;

    make_path(path, sizeof(path), "switches/drive_c/wineps5-fg.txt");
    assert(!forever_mkdirs(root));
    assert(!forever_menu_rewrite_switch(path, "fg", 0));
    assert(text_is("switches/drive_c/wineps5-fg.txt", "fg=off\n"));
    assert(!forever_menu_read_switch(path, "fg", 1, &enabled) && !enabled);

    put("switches/drive_c/wineps5-fg.txt", "method=auto  fg=off\nmult=3 flow=0.75\n");
    assert(!forever_menu_rewrite_switch(path, "fg", 1));
    assert(text_is("switches/drive_c/wineps5-fg.txt",
                   "method=auto  fg=on\nmult=3 flow=0.75\n"));
    assert(!forever_menu_read_switch(path, "fg", 0, &enabled) && enabled);

    put("switches/drive_c/wineps5-fg.txt", "fg=auto method=auto mult=2\n");
    assert(!forever_menu_read_frame_generation(path, FOREVER_FG_ON, &fg_mode));
    assert(fg_mode == FOREVER_FG_AUTO);
    make_path(fg, sizeof(fg), "switches/drive_c/independent-fg.txt");
    make_path(hdr, sizeof(hdr), "switches/drive_c/independent-hdr.txt");
    make_path(hud, sizeof(hud), "switches/drive_c/independent-hud.txt");
    make_path(voice, sizeof(voice), "switches/drive_c/independent-voice.txt");
    make_path(mouse, sizeof(mouse), "switches/drive_c/wineps5-mouse.txt");
    assert(!forever_menu_read_switch(mouse, "invert_scroll", 0, &invert_scroll) && !invert_scroll);
    assert(!forever_menu_rewrite_switch(mouse, "invert_scroll", 1));
    assert(text_is("switches/drive_c/wineps5-mouse.txt", "invert_scroll=on\n"));
    put("switches/drive_c/wineps5-mouse.txt", "speed=2\tinvert_scroll=off\nother=keep\n");
    assert(!forever_menu_rewrite_switch(mouse, "invert_scroll", 1));
    assert(text_is("switches/drive_c/wineps5-mouse.txt",
                   "speed=2\tinvert_scroll=on\nother=keep\n"));
    assert(!forever_menu_read_switch(mouse, "invert_scroll", 0, &invert_scroll) && invert_scroll);
    assert(!forever_menu_rewrite_switch(mouse, "invert_scroll", 0));
    assert(text_is("switches/drive_c/wineps5-mouse.txt",
                   "speed=2\tinvert_scroll=off\nother=keep\n"));
    put("switches/drive_c/wineps5-mouse.txt", "invert_scroll=invalid other=keep\n");
    assert(forever_menu_read_switch(mouse, "invert_scroll", 0, &invert_scroll) == -EINVAL);
    assert(!invert_scroll);
    assert(!forever_menu_rewrite_switch(mouse, "invert_scroll", 1));
    assert(text_is("switches/drive_c/wineps5-mouse.txt", "invert_scroll=on other=keep\n"));
    {
        int touchpad = -1;
        /* Absent: on. Both switches share the file without touching each other. */
        assert(!forever_menu_read_switch(mouse, "touchpad_mouse", 1, &touchpad) && touchpad);
        assert(!forever_menu_rewrite_switch(mouse, "touchpad_mouse", 0));
        assert(text_is("switches/drive_c/wineps5-mouse.txt",
                       "invert_scroll=on other=keep\ntouchpad_mouse=off\n"));
        assert(!forever_menu_read_switch(mouse, "touchpad_mouse", 1, &touchpad) && !touchpad);
        assert(!forever_menu_read_switch(mouse, "invert_scroll", 0, &invert_scroll) && invert_scroll);
        assert(!forever_menu_rewrite_switch(mouse, "invert_scroll", 0));
        assert(text_is("switches/drive_c/wineps5-mouse.txt",
                       "invert_scroll=off other=keep\ntouchpad_mouse=off\n"));
        assert(!forever_menu_rewrite_switch(mouse, "touchpad_mouse", 1));
        assert(text_is("switches/drive_c/wineps5-mouse.txt",
                       "invert_scroll=off other=keep\ntouchpad_mouse=on\n"));
        /* The controller choice of older versions stays unread in the file. */
        put("switches/drive_c/wineps5-mouse.txt", "invert_scroll=off\ndualsense=off\ntouchpad_mouse=on\n");
        assert(!forever_menu_rewrite_switch(mouse, "touchpad_mouse", 0));
        assert(text_is("switches/drive_c/wineps5-mouse.txt",
                       "invert_scroll=off\ndualsense=off\ntouchpad_mouse=off\n"));
        put("switches/drive_c/wineps5-mouse.txt", "invert_scroll=on other=keep\n");
    }
    put("switches/drive_c/independent-fg.txt", "fg=invalid\n");
    put("switches/drive_c/independent-hdr.txt", "hdr=off\n");
    put("switches/drive_c/independent-hud.txt", "hud=on\n");
    assert(!forever_menu_read_switch(voice, "voice", 0, &voice_enabled) && !voice_enabled);
    put("switches/drive_c/independent-voice.txt", "voice=on device=default\n");
    assert(forever_menu_read_settings(fg, hdr, hud, mouse, voice,
        &fg_mode, &hdr_enabled, &hud_enabled, &invert_scroll, &voice_enabled) == -EINVAL);
    assert(fg_mode == FOREVER_FG_ON);
    assert(!hdr_enabled && hud_enabled); /* one bad setting cannot hide the other two */
    assert(voice_enabled); /* bad FG must not hide the independent voice setting */
    assert(invert_scroll); /* bad FG must not hide the independent mouse setting */
    put("switches/drive_c/independent-fg.txt", "fg=on\n");
    put("switches/drive_c/wineps5-mouse.txt", "invert_scroll=on invert_scroll=off\n");
    assert(forever_menu_read_settings(fg, hdr, hud, mouse, voice,
        &fg_mode, &hdr_enabled, &hud_enabled, &invert_scroll, &voice_enabled) == -EINVAL);
    assert(invert_scroll && voice_enabled && hud_enabled && !hdr_enabled); /* invalid: default On */
    assert(forever_menu_rewrite_switch(mouse, "invert_scroll", 1) == -EINVAL);
    assert(text_is("switches/drive_c/wineps5-mouse.txt", "invert_scroll=on invert_scroll=off\n"));
    assert(!unlink(mouse));
    assert(!forever_menu_read_settings(fg, hdr, hud, mouse, voice,
        &fg_mode, &hdr_enabled, &hud_enabled, &invert_scroll, &voice_enabled));
    assert(invert_scroll); /* no mouse file: On by default */
    assert(!forever_menu_rewrite_switch(voice, "voice", 0));
    assert(text_is("switches/drive_c/independent-voice.txt", "voice=off device=default\n"));
    assert(!forever_menu_rewrite_switch(voice, "voice", 1));
    assert(text_is("switches/drive_c/independent-voice.txt", "voice=on device=default\n"));
    {
        int english = -1;
        assert(!forever_menu_read_voice_language(voice, &english) && !english); /* absent: Auto */
        assert(!forever_menu_rewrite_value(voice, "voice_language", "en"));
        assert(text_is("switches/drive_c/independent-voice.txt",
                       "voice=on device=default\nvoice_language=en\n"));
        assert(!forever_menu_read_voice_language(voice, &english) && english);
        assert(!forever_menu_read_switch(voice, "voice", 0, &voice_enabled) && voice_enabled);
        assert(!forever_menu_rewrite_switch(voice, "voice", 0)); /* keys never alias */
        assert(text_is("switches/drive_c/independent-voice.txt",
                       "voice=off device=default\nvoice_language=en\n"));
        assert(!forever_menu_rewrite_value(voice, "voice_language", "auto"));
        assert(text_is("switches/drive_c/independent-voice.txt",
                       "voice=off device=default\nvoice_language=auto\n"));
        assert(!forever_menu_read_voice_language(voice, &english) && !english);
        put("switches/drive_c/independent-voice.txt", "voice=on voice_language=fr\n");
        assert(forever_menu_read_voice_language(voice, &english) == -EINVAL && !english);
        make_path(path, sizeof(path), "switches/missing-voice.txt");
        assert(!forever_menu_read_voice_language(path, &english) && !english);
        put("switches/drive_c/independent-voice.txt", "voice=on device=default\n");
    }
    make_path(voice, sizeof(voice), "switches/new-voice.txt");
    assert(!forever_menu_rewrite_switch(voice, "voice", 1));
    assert(text_is("switches/new-voice.txt", "voice=on\n"));

    make_path(path, sizeof(path), "switches/drive_c/wineps5-hud.txt");
    put("switches/drive_c/wineps5-hud.txt", "hud=off pos=br scale=3");
    assert(!forever_menu_rewrite_switch(path, "hud", 1));
    assert(text_is("switches/drive_c/wineps5-hud.txt", "hud=on pos=br scale=3"));

    put("switches/drive_c/duplicate.txt", "fg=on fg=off\n");
    make_path(path, sizeof(path), "switches/drive_c/duplicate.txt");
    assert(forever_menu_rewrite_switch(path, "fg", 1) == -EINVAL);
    assert(text_is("switches/drive_c/duplicate.txt", "fg=on fg=off\n"));
}

static void install_channel(const char *channel, const char *executable)
{
    char relative[512];
    snprintf(relative, sizeof(relative), "hdr/prefix/drive_c/Program Files (x86)/World of Warcraft/%s/%s",
             channel, executable);
    put(relative, "MZ");
}

static void test_hdr_config(void)
{
    char share[1024], prefix[1024], flag[1024];
    int enabled = -1;

    make_path(share, sizeof(share), "hdr/share");
    make_path(prefix, sizeof(prefix), "hdr/prefix");
    make_path(flag, sizeof(flag), "hdr/prefix/drive_c/wineps5-hdr-output.txt");
    put("hdr/share/Config.wtf", "SET GxApi \"D3D12\"\nSET HDROutput \"1\"\nSET HDRFactor \"2\"\n");
    install_channel("_forever_", "Wow.exe");
    install_channel("_classic_beta_", "WowB.exe");
    install_channel("_retail_", "Wow.exe");
    install_channel("_classic_era_", "WowClassic.exe");
    install_channel("_anniversary_", "WowClassic.exe");
    install_channel("_future_", "wOwFuture.EXE");
    put("hdr/prefix/drive_c/Program Files (x86)/World of Warcraft/_forever_/WTF/Config.wtf",
        "SET mine \"keep\"\r\nSET HDROutput \"1\"\r\nSET HDRFactor \"1.7\"\r\n");

    assert(forever_menu_set_wow_hdr(share, prefix, 0) == 6);
    assert(text_is("hdr/prefix/drive_c/Program Files (x86)/World of Warcraft/_forever_/WTF/Config.wtf",
                   "SET mine \"keep\"\r\nSET HDROutput \"0\"\r\nSET HDRFactor \"1.7\"\r\n"));
    assert(text_is("hdr/prefix/drive_c/Program Files (x86)/World of Warcraft/_classic_beta_/WTF/Config.wtf",
                   "SET GxApi \"D3D12\"\nSET HDROutput \"0\"\nSET HDRFactor \"2\"\n"));
    assert(text_is("hdr/prefix/drive_c/Program Files (x86)/World of Warcraft/_retail_/WTF/Config.wtf",
                   "SET GxApi \"D3D12\"\nSET HDROutput \"0\"\nSET HDRFactor \"2\"\n"));
    assert(text_is("hdr/prefix/drive_c/Program Files (x86)/World of Warcraft/_future_/WTF/Config.wtf",
                   "SET GxApi \"D3D12\"\nSET HDROutput \"0\"\nSET HDRFactor \"2\"\n"));
    assert(!forever_menu_rewrite_switch(flag, "hdr", 0));
    assert(!forever_menu_read_switch(flag, "hdr", 1, &enabled) && !enabled);
    assert(!forever_menu_hdr_runtime_enabled(flag));

    assert(forever_menu_set_wow_hdr(share, prefix, 1) == 6);
    assert(text_is("hdr/prefix/drive_c/Program Files (x86)/World of Warcraft/_forever_/WTF/Config.wtf",
                   "SET mine \"keep\"\r\nSET HDROutput \"1\"\r\nSET HDRFactor \"1.7\"\r\n"));
    assert(!forever_menu_rewrite_switch(flag, "hdr", 1));
    assert(forever_menu_hdr_runtime_enabled(flag));

    make_path(flag, sizeof(flag), "hdr/missing-flag.txt");
    assert(forever_menu_hdr_runtime_enabled(flag)); /* existing HDR-on profile is the fallback */
}

static void test_reset_settings(void)
{
#define RESET_WOW(folder, file) "reset/prefix/drive_c/Program Files (x86)/World of Warcraft/" folder "/" file
    char share[512], prefix[512], drive_c[512], paths[6][1024];
    static const char *const names[] = {"wineps5-fg.txt", "wineps5-hdr-output.txt", "wineps5-hud.txt",
                                        "wineps5-mouse.txt", "wineps5-voice.txt", "wineps5-autostart.txt"};
    struct forever_menu_values values;
    int english, touchpad, autostart;
    make_path(share, sizeof(share), "reset/share");
    make_path(prefix, sizeof(prefix), "reset/prefix");
    make_path(drive_c, sizeof(drive_c), "reset/prefix/drive_c");
    for (unsigned i = 0; i < 6; i++) snprintf(paths[i], sizeof(paths[i]), "%s/%s", drive_c, names[i]);
    put("reset/share/Config.wtf", "SET RenderScale \"0.5\"\nSET Brightness \"50\"\nSET HDROutput \"1\"\n");
    put(RESET_WOW("_forever_", "Wow.exe"), "MZ");
    put(RESET_WOW("_retail_", "Wow.exe"), "MZ"); /* has no settings yet */
    put(RESET_WOW("_forever_", "WTF/Config.wtf"),
        "SET uiScale \"0.9\"\nSET HDROutput \"0\"\nSET Brightness \"60\"\nSET RenderScale \"1\"\n");
    /* Everything changed, one file damaged and one with a value set by hand. */
    put("reset/prefix/drive_c/wineps5-fg.txt", "fg=off fg=on mult=4\n");
    put("reset/prefix/drive_c/wineps5-hdr-output.txt", "hdr=off\n");
    put("reset/prefix/drive_c/wineps5-hud.txt", "hud=on pos=br scale=4\n");
    put("reset/prefix/drive_c/wineps5-mouse.txt", "invert_scroll=off\ndualsense=off\ntouchpad_mouse=off\n");
    put("reset/prefix/drive_c/wineps5-voice.txt", "voice=on\nvoice_language=en\n");
    put("reset/prefix/drive_c/wineps5-autostart.txt", "wow=wowf\n");
    put("reset/prefix/drive_c/wineps5-tune.txt", "log=on\n");
    for (unsigned pass = 0; pass < 2; pass++) /* again changes nothing */
    {
        assert(!forever_menu_reset_settings(drive_c, share, prefix));
        assert(!forever_menu_read_settings(paths[0], paths[1], paths[2], paths[3], paths[4], &values.frame_generation,
                                           &values.hdr, &values.hud, &values.invert_scroll, &values.voice));
        assert(!forever_menu_read_voice_language(paths[4], &english));
        assert(text_is("reset/prefix/drive_c/wineps5-mouse.txt", "invert_scroll=on\ntouchpad_mouse=on\n"));
        assert(!forever_menu_read_switch(paths[3], "touchpad_mouse", 0, &touchpad));
        assert(!forever_menu_read_autostart(paths[5], &autostart) && !autostart);
        assert(values.frame_generation == FOREVER_FG_ON && values.hdr && !values.hud && values.invert_scroll &&
               !values.voice && !english && touchpad);
        assert(text_is("reset/prefix/drive_c/wineps5-fg.txt", FOREVER_FG_DEFAULT));
        assert(text_is("reset/prefix/drive_c/wineps5-hud.txt", FOREVER_HUD_DEFAULT));
        assert(text_is("reset/prefix/drive_c/wineps5-tune.txt", "log=on\n"));
        assert(text_is(RESET_WOW("_forever_", "WTF/Config.wtf"),
                       "SET uiScale \"0.9\"\nSET HDROutput \"1\"\nSET Brightness \"50\"\nSET RenderScale \"0.5\"\n"));
        assert(text_is(RESET_WOW("_retail_", "WTF/Config.wtf"),
                       "SET RenderScale \"0.5\"\nSET Brightness \"50\"\nSET HDROutput \"1\"\n"));
    }
    /* What cannot be written is reported, and the rest is still reset. */
    put("reset/prefix/drive_c/wineps5-hud.txt", "hud=on\n");
    assert(!unlink(paths[0]) && !mkdir(paths[0], 0755));
    assert(forever_menu_reset_settings(drive_c, share, prefix) < 0);
    assert(text_is("reset/prefix/drive_c/wineps5-hud.txt", FOREVER_HUD_DEFAULT));
#undef RESET_WOW
}

static void test_reset_menu(void)
{
    static struct forever_menu_state menu;
    struct forever_menu_values values = {FOREVER_FG_ON, 1, 0, 1, 1, 0, 1, 0, "", 0};
    char text[FOREVER_MENU_TEXT_BYTES];
    unsigned line = 0;
    forever_menu_init(&menu);
    forever_menu_open(&menu, &values);
    forever_menu_render(&menu, text, sizeof(text));
    assert(!strncmp(text, " Forever Launcher " FOREVER_VERSION "\n", strlen(" Forever Launcher " FOREVER_VERSION "\n")));
    assert(strstr(text, "Reset all settings\n"));
    for (const char *at = text; at < strstr(text, "Reset all settings"); at++) line += *at == '\n';
    assert(line == FOREVER_MENU_LINE_RESET_SETTINGS && FOREVER_MENU_LINE_REINSTALL == line + 1);
    assert(!forever_menu_click_guarded(&menu, 0)); /* only questions are guarded */

    /* Pressing the row, and pressing it twice, changes nothing. */
    assert(forever_menu_click_line(&menu, FOREVER_MENU_LINE_RESET_SETTINGS, -1).command == FOREVER_MENU_COMMAND_NONE);
    assert(menu.page == FOREVER_MENU_CONFIRM_RESET_SETTINGS && !menu.confirmation_selected);
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "Reset all settings?") && strstr(text, "This cannot be undone.") &&
           strstr(text, "Voice-to-Text turns off") && strstr(text, "> Cancel\n") && strstr(text, "  Reset all settings\n"));
    line = 0;
    for (const char *at = text; at < strstr(text, "> Cancel"); at++) line += *at == '\n';
    assert(line == FOREVER_MENU_LINE_CANCEL);
    assert(forever_menu_click_guarded(&menu, 0) && forever_menu_click_guarded(&menu, 500000)); /* a double click */
    assert(!forever_menu_click_guarded(&menu, FOREVER_MENU_CLICK_GUARD_US));
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_NONE);
    assert(menu.page == FOREVER_MENU_MAIN && menu.selected == FOREVER_MENU_RESET_SETTINGS);

    /* Back also leaves, with Confirm chosen; the next question starts on Cancel. */
    forever_menu_select(&menu);
    forever_menu_move(&menu, 1);
    assert(menu.confirmation_selected);
    assert(forever_menu_back(&menu).command == FOREVER_MENU_COMMAND_NONE);
    assert(menu.page == FOREVER_MENU_MAIN && menu.selected == FOREVER_MENU_RESET_SETTINGS);
    forever_menu_select(&menu);
    assert(!menu.confirmation_selected);

    /* Only moving to Confirm and pressing it, or clicking it, resets. */
    forever_menu_move(&menu, 1);
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_RESET_SETTINGS);
    assert(menu.page == FOREVER_MENU_MAIN && menu.selected == FOREVER_MENU_RESET_SETTINGS);
    forever_menu_select(&menu);
    assert(forever_menu_click_line(&menu, FOREVER_MENU_LINE_CONFIRM, -1).command == FOREVER_MENU_COMMAND_RESET_SETTINGS);

    menu.voice_downloading = 1; /* like every setting, waits for the model download */
    forever_menu_click_line(&menu, FOREVER_MENU_LINE_RESET_SETTINGS, -1);
    assert(menu.page == FOREVER_MENU_MAIN);
}

static void test_deletion_scope(void)
{
    char prefix[512], path[1024];

    make_path(prefix, sizeof(prefix), "delete/prefix");

    snprintf(path, sizeof(path), "%s/drive_c/Program Files (x86)/Battle.net/child", prefix);
    assert(!forever_menu_delete_path_allowed(prefix, path, 0)); /* a child is never an allowed root */
    snprintf(path, sizeof(path), "%s/drive_c/Program Files (x86)/World of Warcraft", prefix);
    assert(!forever_menu_delete_path_allowed(prefix, path, 1));
    snprintf(path, sizeof(path), "%s/drive_c/Program Files (x86)/Battle.net", prefix);
    assert(forever_menu_delete_path_allowed(prefix, path, 0));
    snprintf(path, sizeof(path), "%s/drive_c/Battle.net-Setup.exe", prefix);
    assert(!forever_menu_delete_path_allowed(prefix, path, 0));
    assert(forever_menu_delete_path_allowed(prefix, path, 1));

    /* Traversal is broker-owned and is exercised through serve_menu_remove;
     * this helper only proves that no caller can widen the fixed root set. */
}

static const char *row_name(const struct forever_menu_state *menu, size_t index)
{
    const struct forever_addon_row *row = forever_menu_addon_row(menu, index);
    assert(row);
    return row->name;
}

static struct forever_addon_row *add_row(struct forever_addon_snapshot *snapshot, const char *key,
                                         const char *name, const char *description)
{
    struct forever_addon_row *row = &snapshot->rows[snapshot->count++];
    memset(row, 0, sizeof(*row));
    snprintf(row->key, sizeof(row->key), "%s", key);
    snprintf(row->name, sizeof(row->name), "%s", name);
    snprintf(row->description, sizeof(row->description), "%s", description);
    row->installable = 1;
    return row;
}

static void open_find(struct forever_menu_state *menu, struct forever_addon_snapshot *snapshot)
{
    struct forever_menu_values values = {FOREVER_FG_AUTO, 1, 0, 0, 0, 0, 1, 0, "", 0};
    forever_menu_init(menu);
    forever_menu_open(menu, &values);
    menu->page = FOREVER_MENU_ADDON_PAGE;
    menu->addon_tab = FOREVER_ADDON_FIND;
    forever_menu_addon_snapshot(menu, snapshot);
}

static void test_find_search_and_github(void)
{
    static struct forever_menu_state menu;
    static struct forever_addon_snapshot snapshot = {.tab = FOREVER_ADDON_FIND};
    struct forever_menu_result result;
    char repo[FOREVER_ADDON_KEY_BYTES], error[FOREVER_MENU_STATUS_BYTES];
    char text[FOREVER_MENU_TEXT_BYTES];

    add_row(&snapshot, "cat:zulu", "Zulu", "A bags organizer.")->downloads = 10;
    add_row(&snapshot, "cat:cafe", "Caf\xc3\xa9", "Recipes.")->downloads = 5;
    add_row(&snapshot, "cat:alpha", "Alpha", "RAID tools.")->downloads = 30;
    add_row(&snapshot, "cat:beta", "Beta", "Nothing.")->downloads = 20;
    snprintf(snapshot.rows[2].github, sizeof(snapshot.rows[2].github), "Owner/Alpha");

    /* One row for both ways to find an addon, and no other special row. */
    open_find(&menu, &snapshot);
    assert(menu.addon_count == 5 && !strcmp(row_name(&menu, 1), "Alpha") &&
           !strcmp(row_name(&menu, 4), "Zulu"));
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "> Search or add from GitHub\t") && !strstr(text, "Search..."));

    /* What is typed is on that row at once, with a caret while typing. */
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_ADDONS_SEARCH_IME);
    menu.addon_typing = 1;
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "  Search: |\t") || strstr(text, "> Search: |\t"));
    assert(forever_menu_find_append(&menu, "rA"));
    assert(forever_menu_find_append(&menu, "iD"));
    assert(!strcmp(menu.addon_query, "rAiD"));
    assert(menu.addon_count == 2 && menu.addon_selected == 1);
    assert(!strcmp(row_name(&menu, 1), "Alpha")); /* description match */
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "Search: rAiD|\t1 found"));
    menu.addon_typing = 0;
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "Search: rAiD\t1 found"));
    menu.addon_loading = 1; /* Circle still clears while an install is running. */
    result = forever_menu_back(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_NONE);
    assert(menu.page == FOREVER_MENU_ADDON_PAGE && !menu.addon_query[0]);
    assert(menu.addon_count == 5); /* Circle clears before leaving Find. */
    result = forever_menu_back(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_CLOSE);

    /* An addon with modules is one row, which opens the choice of its parts. */
    {
        static struct forever_addon_snapshot suite;
        suite = snapshot;
        add_row(&suite, "cat:s", "Suite", "Everything.")->modules = 2;
        add_row(&suite, "cat:s:Two", "Suite: Two", "Second.")->part = 1;
        add_row(&suite, "cat:s:Fish", "Suite: Fish", "Rods.")->part = 1;
        add_row(&suite, "cat:s2:x", "Tail", "Its own addon.");
        open_find(&menu, &suite);
        assert(menu.addon_count == 7 && menu.addon_match_count == 6);
        assert(forever_menu_find_set_query(&menu, "rods"));
        assert(menu.addon_count == 2 && !strcmp(row_name(&menu, 1), "Suite"));
        forever_menu_render(&menu, text, sizeof(text));
        assert(strstr(text, "> Suite\t2 modules"));
        assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_NONE);
        assert(menu.addon_count == 3 && !strcmp(row_name(&menu, 0), "Suite") &&
               !strcmp(row_name(&menu, 1), "Suite: Fish") && !strcmp(row_name(&menu, 2), "Suite: Two"));
        /* The second half of a double click installs nothing. */
        assert(forever_menu_click_guarded(&menu, 0) && !forever_menu_click_guarded(&menu, FOREVER_MENU_CLICK_GUARD_US));
        menu.addon_selected = 2;
        result = forever_menu_select(&menu);
        assert(result.command == FOREVER_MENU_COMMAND_ADDONS_INSTALL && !strcmp(result.key, "cat:s:Two"));
        /* The new list after it leaves the choice open, on the same row. */
        forever_menu_addon_snapshot(&menu, &suite);
        assert(menu.addon_count == 3 && menu.addon_selected == 2);
        menu.addon_loading = 0;
        assert(forever_menu_back(&menu).command == FOREVER_MENU_COMMAND_NONE);
        assert(!strcmp(menu.addon_query, "rods") && menu.addon_count == 2 && menu.addon_selected == 1);
        forever_menu_select(&menu);
        menu.addon_selected = 0;
        result = forever_menu_select(&menu);
        assert(result.command == FOREVER_MENU_COMMAND_ADDONS_INSTALL && !strcmp(result.key, "cat:s"));
        /* Gone from the catalogue: the results again. */
        forever_menu_addon_snapshot(&menu, &snapshot);
        assert(!menu.addon_suite[0] && menu.addon_count == 1);
    }

    open_find(&menu, &snapshot);
    assert(forever_menu_find_set_query(&menu, "\xc3\xa9"));
    assert(menu.addon_count == 2 && !strcmp(row_name(&menu, 1), "Caf\xc3\xa9"));
    assert(forever_menu_find_set_query(&menu, "absent"));
    assert(menu.addon_count == 1 && menu.addon_selected == 0);
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "No addons match \"absent\""));

    assert(forever_menu_find_set_query(&menu, "old")); /* the live keyboard query */
    forever_menu_find_ime(&menu, "replacement", 0);
    assert(!strcmp(menu.addon_query, "old")); /* IME cancel keeps the typed query. */
    forever_menu_find_ime(&menu, "be", 1);
    assert(!strcmp(menu.addon_query, "be") && !strcmp(row_name(&menu, 1), "Beta"));
    assert(forever_menu_find_backspace(&menu));
    assert(!strcmp(menu.addon_query, "b"));
    assert(!strcmp(row_name(&menu, 1), "Beta") && !strcmp(row_name(&menu, 2), "Zulu")); /* names first */
    {
        /* Of a long link the end stays visible. */
        char long_query[400];
        memset(long_query, 'w', sizeof(long_query) - 1);
        long_query[sizeof(long_query) - 1] = 0;
        assert(forever_menu_find_set_query(&menu, long_query));
        assert(strlen(menu.addon_query) == FOREVER_ADDON_QUERY_BYTES - 1);
        assert(!forever_menu_find_append(&menu, "x"));
        assert(forever_menu_find_set_query(&menu, "https://github.com/someone-with-a-long-name/a-long-name-END"));
        menu.addon_typing = 1;
        forever_menu_render(&menu, text, sizeof(text));
        assert(strstr(text, "Search: \xe2\x80\xa6") && strstr(text, "-long-name-END|\t"));
        menu.addon_typing = 0;
    }

    assert(forever_menu_find_set_query(&menu, ""));
    forever_menu_addon_button(&menu, FOREVER_ADDON_SQUARE);
    assert(menu.addon_sort_downloads);
    assert(!strcmp(row_name(&menu, 1), "Alpha"));
    assert(!strcmp(row_name(&menu, 2), "Beta"));
    assert(forever_menu_find_set_query(&menu, "a"));
    assert(!strcmp(row_name(&menu, 1), "Alpha"));
    assert(!strcmp(row_name(&menu, 2), "Beta")); /* filtering preserves sort */

    assert(!forever_menu_github_repo("owner/repo", repo, sizeof(repo), error, sizeof(error)));
    assert(!strcmp(repo, "owner/repo"));
    assert(!forever_menu_github_repo("owner/repo.git/", repo, sizeof(repo), error, sizeof(error)));
    assert(!strcmp(repo, "owner/repo"));
    assert(!forever_menu_github_repo("https://github.com/Owner/re_po/releases/latest",
                                     repo, sizeof(repo), error, sizeof(error)));
    assert(!strcmp(repo, "Owner/re_po"));
    assert(!forever_menu_github_repo("https://www.github.com/a/b.git/", repo, sizeof(repo),
                                     error, sizeof(error)));
    assert(!strcmp(repo, "a/b"));
    assert(!forever_menu_github_repo("github.com/a/b?tab=readme", repo, sizeof(repo), error, sizeof(error)));
    assert(!strcmp(repo, "a/b"));
    static const char *const refused[] = {
        "http://github.com/a/b", "https://example.com/a/b", "owner", "owner/re po",
        "owner/repo?x=1", "owner/", "/repo", "own.er/repo"};
    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++)
        assert(forever_menu_github_repo(refused[i], repo, sizeof(repo), error, sizeof(error)));
    {
        char too_long[110] = {0};
        memset(too_long, 'a', 101);
        snprintf(too_long + 101, sizeof(too_long) - 101, "/b");
        assert(forever_menu_github_repo(too_long, repo, sizeof(repo), error, sizeof(error)));
    }

    /* A search result installs. */
    open_find(&menu, &snapshot);
    result = forever_menu_select(&menu); /* pad CROSS on Search */
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_SEARCH_IME);
    forever_menu_find_ime(&menu, "bags", 1); /* diag `text bags` confirms the IME */
    result = forever_menu_select(&menu); /* next pad CROSS selects the first result */
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_INSTALL);
    assert(!strcmp(result.key, "cat:zulu"));

    /* A link the catalogue does not know offers itself, and says what it is. */
    open_find(&menu, &snapshot);
    forever_menu_find_ime(&menu, "https://github.com/owner/repo.git", 1);
    assert(menu.addon_count == 2 && menu.addon_selected == 1);
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "> Install owner/repo\tfrom GitHub"));
    result = forever_menu_select(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_INSTALL_GITHUB);
    assert(!strcmp(result.key, "owner/repo") && menu.addon_loading);

    /* A known one is the catalogue's row, which knows how to update it. */
    open_find(&menu, &snapshot);
    forever_menu_find_ime(&menu, "github.com/owner/alpha", 1);
    assert(menu.addon_count == 2 && !strcmp(row_name(&menu, 1), "Alpha"));
    result = forever_menu_select(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_INSTALL && !strcmp(result.key, "cat:alpha"));
}

static void test_exit_menu(void)
{
    static struct forever_menu_state menu;
    struct forever_menu_values values = {FOREVER_FG_ON, 1, 0, 1, 0, 0, 1, 0, "", 0};
    char text[FOREVER_MENU_TEXT_BYTES];
    const char *close_row, *exit_row;

    forever_menu_init(&menu);
    forever_menu_open(&menu, &values);
    forever_menu_render(&menu, text, sizeof(text));
    close_row = strstr(text, " Close\n");
    exit_row = strstr(text, " Exit Battle.net\n");
    assert(close_row && exit_row && close_row < exit_row);
    assert(!strcmp(exit_row, " Exit Battle.net\n\n"));
    assert(FOREVER_MENU_LINE_EXIT == FOREVER_MENU_LINE_CLOSE + 1);
    forever_menu_move(&menu, -1);
    assert(menu.selected == FOREVER_MENU_EXIT);
    forever_menu_move(&menu, -1);
    assert(menu.selected == FOREVER_MENU_CLOSE);
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_CLOSE);
    forever_menu_move(&menu, 1);
    assert(menu.selected == FOREVER_MENU_EXIT);
    forever_menu_move(&menu, 1);
    assert(menu.selected == FOREVER_MENU_ADDONS);

    assert(forever_menu_click_line(&menu, FOREVER_MENU_LINE_EXIT, -1).command ==
           FOREVER_MENU_COMMAND_NONE);
    assert(menu.selected == FOREVER_MENU_EXIT && menu.page == FOREVER_MENU_CONFIRM_EXIT);
    assert(!menu.confirmation_selected);
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "Exit Battle.net and Forever Launcher?"));
    assert(strstr(text, "> Cancel\n") && strstr(text, "  Exit\n"));
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_NONE);
    assert(menu.page == FOREVER_MENU_MAIN && menu.selected == FOREVER_MENU_EXIT);

    forever_menu_select(&menu);
    forever_menu_move(&menu, 1);
    assert(menu.confirmation_selected);
    assert(forever_menu_back(&menu).command == FOREVER_MENU_COMMAND_NONE);
    assert(menu.page == FOREVER_MENU_MAIN && menu.selected == FOREVER_MENU_EXIT);
    forever_menu_select(&menu);
    assert(!menu.confirmation_selected);
    assert(forever_menu_click_line(&menu, FOREVER_MENU_LINE_CANCEL, -1).command ==
           FOREVER_MENU_COMMAND_NONE);
    assert(menu.page == FOREVER_MENU_MAIN && menu.selected == FOREVER_MENU_EXIT);
    forever_menu_select(&menu);
    forever_menu_move(&menu, -1);
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_EXIT);
    forever_menu_back(&menu);
    forever_menu_select(&menu);
    assert(forever_menu_click_line(&menu, FOREVER_MENU_LINE_CONFIRM, -1).command ==
           FOREVER_MENU_COMMAND_EXIT);

    forever_menu_open(&menu, &values);
    menu.voice_downloading = 1;
    forever_menu_click_line(&menu, FOREVER_MENU_LINE_EXIT, -1);
    assert(menu.page == FOREVER_MENU_CONFIRM_EXIT);
    assert(forever_menu_click_line(&menu, FOREVER_MENU_LINE_CONFIRM, -1).command ==
           FOREVER_MENU_COMMAND_EXIT); /* the native lifetime guard refuses a busy exit */
}

static void test_state_machine(void)
{
    static struct forever_menu_state menu;
    struct forever_menu_values values = {FOREVER_FG_AUTO, 1, 0, 0, 0, 0, 1, 0, "", 0};
    static struct forever_addon_snapshot snapshot = {.tab = FOREVER_ADDON_FIND};
    struct forever_menu_result result;
    char text[FOREVER_MENU_TEXT_BYTES];

    static const enum forever_menu_item order[] = {
        FOREVER_MENU_FRAME_GENERATION, FOREVER_MENU_HDR, FOREVER_MENU_HUD, FOREVER_MENU_INVERT_SCROLL,
        FOREVER_MENU_TOUCHPAD_MOUSE, FOREVER_MENU_VOICE, FOREVER_MENU_VOICE_LANGUAGE,
        FOREVER_MENU_AUTOSTART, FOREVER_MENU_RESET_SETTINGS};
    forever_menu_init(&menu);
    assert(!forever_menu_is_open(&menu));
    forever_menu_open(&menu, &values);
    assert(menu.page == FOREVER_MENU_MAIN && menu.selected == FOREVER_MENU_ADDONS);
    forever_menu_move(&menu, -1);
    assert(menu.selected == FOREVER_MENU_EXIT);
    forever_menu_move(&menu, 1);
    assert(menu.selected == FOREVER_MENU_ADDONS);
    for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); i++)
    {
        forever_menu_move(&menu, 1);
        assert(menu.selected == order[i]);
    }
    forever_menu_open(&menu, &values);
    result = forever_menu_select(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_OPEN);
    assert(menu.page == FOREVER_MENU_ADDON_PAGE && menu.addon_loading);
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, " Addons \xe2\x80\x94 Detecting installed WoW channels"));
    assert(strstr(text, "[Installed]") && strstr(text, "ZIP files"));

    /* The installed list answers the opening; the others arrive by themselves. */
    snapshot.tab = FOREVER_ADDON_INSTALLED;
    snapshot.channel_count = 3;
    snprintf(snapshot.channels[0].path, sizeof(snapshot.channels[0].path), "C:\\_retail_");
    snprintf(snapshot.channels[0].label, sizeof(snapshot.channels[0].label), "WoW Retail");
    snprintf(snapshot.channels[1].path, sizeof(snapshot.channels[1].path), "C:\\_classic_era_");
    snprintf(snapshot.channels[1].label, sizeof(snapshot.channels[1].label), "WoW Classic Era");
    add_row(&snapshot, "cat:beta", "Beta", "")->update_available = 1;
    add_row(&snapshot, "cat:old", "Old", "");
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(!menu.addon_loading && menu.addon_count == 2);

    /* A check that failed does not go on for ever. */
    menu.addon_installed_rows[1].checking = 1;
    snapshot.failed = 1;
    snprintf(snapshot.notice, sizeof(snapshot.notice), "No answer.");
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(!menu.addon_installed_rows[1].checking && !strcmp(menu.addon_installed_rows[1].status, "check failed"));
    for (size_t i = 0; i < menu.addon_count; i++) menu.addon_installed_rows[i].update_available = 0;
    assert(forever_menu_addon_button(&menu, FOREVER_ADDON_TRIANGLE).command == FOREVER_MENU_COMMAND_NONE);
    assert(!strcmp(menu.status, "No answer."));
    menu.addon_lists[FOREVER_ADDON_INSTALLED].notice[0] = 0;
    forever_menu_addon_button(&menu, FOREVER_ADDON_TRIANGLE);
    assert(strstr(menu.status, "some addons could not be checked"));
    snapshot.failed = 0;
    snapshot.notice[0] = 0;
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(!menu.addon_installed_rows[1].check_failed);

    /* Changing tabs asks the service for nothing, and never waits. */
    assert(!strcmp(row_name(&menu, 0), "Beta"));
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "[Installed (1 update)]"));
    menu.addon_loading = 1;
    assert(forever_menu_addon_button(&menu, FOREVER_ADDON_RIGHT).command == FOREVER_MENU_COMMAND_NONE);
    assert(menu.addon_tab == FOREVER_ADDON_FIND);
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "Loading...") || menu.status[0]);

    snapshot.tab = FOREVER_ADDON_FIND;
    snapshot.partial = 1;
    snapshot.count = 0;
    {
        struct forever_addon_row *row = add_row(&snapshot, "cat:curse", "Curse Example", "Link only.");
        row->curse_only = 1;
        row->installable = 0;
        row->downloads = 42;
        add_row(&snapshot, "cat:alpha", "Alpha", "A useful addon.")->downloads = 7;
    }
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(menu.addon_loading && menu.addon_count == 3); /* not what the user waits for */
    forever_menu_addon_progress(&menu, "Downloading addon... 37%");
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "Downloading addon... 37%"));
    menu.addon_loading = 0;
    menu.status[0] = 0;

    result = forever_menu_addon_button(&menu, FOREVER_ADDON_SQUARE);
    assert(result.command == FOREVER_MENU_COMMAND_NONE && menu.addon_sort_downloads);
    assert(!strcmp(row_name(&menu, 1), "Curse Example"));
    forever_menu_addon_button(&menu, FOREVER_ADDON_SQUARE);
    assert(!menu.addon_sort_downloads && !strcmp(row_name(&menu, 1), "Alpha"));
    menu.addon_selected = 1;
    result = forever_menu_select(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_INSTALL && !strcmp(result.key, "cat:alpha"));
    menu.addon_loading = 0;

    /* A new list keeps the selection on its row, wherever that is now. */
    menu.addon_selected = 2;
    add_row(&snapshot, "cat:aaa", "Aaa", "");
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(menu.addon_count == 4 && menu.addon_selected == 3);
    result = forever_menu_select(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_NONE);
    assert(strstr(menu.status, "Available on CurseForge only"));

    /* A list that could not be loaded keeps the one that is shown. */
    snapshot.failed = 1;
    snapshot.count = 0;
    snprintf(snapshot.message, sizeof(snapshot.message), "The addon service did not answer in time.");
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(menu.addon_count == 4 && strstr(menu.status, "did not answer"));
    snapshot.failed = 0;
    snapshot.message[0] = 0;

    /* ZIP files: looked for again on every visit, asked about, then installed. */
    result = forever_menu_addon_button(&menu, FOREVER_ADDON_RIGHT);
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_LIST_ZIPS && menu.addon_tab == FOREVER_ADDON_ZIPS);
    snapshot.tab = FOREVER_ADDON_ZIPS;
    snapshot.count = 0;
    forever_menu_addon_snapshot(&menu, &snapshot);
    menu.status[0] = 0;
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "/data/forever/prefix/drive_c/Forever/Addons/ZIP"));
    assert(forever_menu_addon_button(&menu, FOREVER_ADDON_SQUARE).command ==
           FOREVER_MENU_COMMAND_ADDONS_LIST_ZIPS);
    snprintf(add_row(&snapshot, "My addon.zip", "My addon.zip", "")->removal, 20, "9f");
    snprintf(snapshot.rows[0].status, sizeof(snapshot.rows[0].status), "Installed");
    forever_menu_addon_snapshot(&menu, &snapshot);
    /* Where the files go is written there too when there are some. */
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "/data/forever/prefix/drive_c/Forever/Addons/ZIP") && strstr(text, "My addon.zip\tInstalled"));
    /* The PS5's files and those on a USB drive are listed apart. */
    assert(strstr(text, "= PS5 folder\t\n> My addon.zip\tInstalled\n= USB drive\tNo ZIP files\n"));
    assert(strstr(text, "main folder of a USB drive"));
    {
        static struct forever_addon_snapshot both;
        static struct forever_menu_state copy;
        copy = menu;
        both.tab = FOREVER_ADDON_ZIPS;
        add_row(&both, "My addon.zip", "My addon.zip", "");
        for (int i = 0; i < 3; i++)
        {
            char key[32], name[32];
            snprintf(key, sizeof(key), "usb0:%d.zip", i);
            snprintf(name, sizeof(name), "%d.zip", i);
            add_row(&both, key, name, "")->usb = 1;
        }
        forever_menu_addon_snapshot(&copy, &both);
        assert(copy.addon_count == 6 && copy.addon_selected == 1);
        /* A heading is neither chosen nor clicked. */
        forever_menu_move(&copy, 1);
        assert(!strcmp(forever_menu_addon_row(&copy, copy.addon_selected)->key, "usb0:0.zip"));
        assert(forever_menu_click_line(&copy, FOREVER_MENU_LINE_ADDON_FIRST, -1).command == FOREVER_MENU_COMMAND_NONE);
        assert(copy.addon_selected == 3);
        forever_menu_move(&copy, 1);
        forever_menu_move(&copy, 1);
        assert(copy.addon_selected == 5 && !copy.addon_scroll); /* all rows fit */
        forever_menu_move(&copy, 1);
        assert(copy.addon_selected == 1 && !copy.addon_scroll); /* with its heading */
        forever_menu_move(&copy, -1);
        assert(copy.addon_selected == 5);
        /* Nothing on the user's drive is ever deleted. */
        assert(forever_menu_addon_button(&copy, FOREVER_ADDON_R3).command == FOREVER_MENU_COMMAND_NONE);
        assert(copy.page == FOREVER_MENU_ADDON_PAGE && strstr(copy.status, "does not delete"));
        result = forever_menu_select(&copy);
        assert(result.command == FOREVER_MENU_COMMAND_ADDONS_INSPECT_ZIP && !strcmp(result.key, "usb0:2.zip"));
        struct forever_addon_zip zip = {.supported = 1, .key = "f|usb0:2.zip", .title = "Two", .note = "New addon."};
        forever_menu_addon_zip(&copy, &zip);
        forever_menu_render(&copy, text, sizeof(text));
        assert(strstr(text, " File on usb0:2.zip\n"));
        forever_menu_back(&copy);
        /* Two names that a row shows alike are told apart before one is deleted. */
        {
            static struct forever_menu_state exact;
            exact = copy;
            exact.addon_selected = 1;
            snprintf(exact.addon_zip_rows[0].key, sizeof(exact.addon_zip_rows[0].key),
                     "  B\xc3\xa4g  \xe9\xbe\x8d 1.zip");
            forever_menu_addon_button(&exact, FOREVER_ADDON_R3);
            forever_menu_render(&exact, text, sizeof(text));
            assert(strstr(text, "\n <20><20>B<00E4>g<20><20><9F8D><20>1.zip\n"));
            forever_menu_back(&exact);
            snprintf(exact.addon_zip_rows[0].key, sizeof(exact.addon_zip_rows[0].key),
                     "A<20>name that goes on in the next row.zip");
            forever_menu_addon_button(&exact, FOREVER_ADDON_R3);
            forever_menu_render(&exact, text, sizeof(text));
            assert(strstr(text, "\n A<3C>20>name<20>that<20>goes<20>on<20>in<20>the<20>next<20>row.zip\n"));
        }
        /* Without the drive the selection goes back to a file that is there. */
        both.count = 1;
        forever_menu_addon_snapshot(&copy, &both);
        assert(copy.addon_count == 3 && copy.addon_selected == 1 && !copy.addon_scroll);
        both.count = 0;
        forever_menu_addon_snapshot(&copy, &both);
        assert(copy.addon_selected == copy.addon_count);
        forever_menu_render(&copy, text, sizeof(text));
        assert(strstr(text, "= PS5 folder\tNo ZIP files\n= USB drive\tNo ZIP files\n"));
        add_row(&both, "usb:", "USB drive", "")->usb = 1;
        both.rows[0].check_failed = 1;
        forever_menu_addon_snapshot(&copy, &both);
        assert(copy.addon_count == 2);
        forever_menu_render(&copy, text, sizeof(text));
        assert(strstr(text, "= USB drive\tCould not be read\n"));
        both.rows[0] = snapshot.rows[0];
        both.count = 4;
        forever_menu_addon_snapshot(&copy, &both);
        assert(copy.addon_selected == 1);
    }
    /* R3 deletes the file, after a question of its own. */
    assert(forever_menu_addon_button(&menu, FOREVER_ADDON_R3).command == FOREVER_MENU_COMMAND_NONE);
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "Delete ZIP file?") && strstr(text, "An installed addon stays.") && strstr(text, "  Delete\n"));
    {
        unsigned line = 0;
        for (const char *at = text; at < strstr(text, "> Cancel"); at++) line += *at == '\n';
        assert(line == FOREVER_MENU_LINE_CANCEL);
    }
    forever_menu_move(&menu, 1);
    result = forever_menu_select(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_DELETE_ZIP && !strcmp(result.key, "9f|My addon.zip"));
    menu.addon_loading = 0;
    result = forever_menu_select(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_INSPECT_ZIP && menu.addon_loading);
    assert(!strcmp(result.key, "My addon.zip"));
    {
        struct forever_addon_zip zip = {.supported = 0, .key = "f|My addon.zip", .title = "Mine",
            .version = "1.0", .note = "Not made for this version of WoW: Mine"};
        forever_menu_addon_zip(&menu, &zip);
        assert(menu.page == FOREVER_MENU_ADDON_PAGE && !menu.addon_loading);
        assert(!strcmp(menu.status, zip.note));
        zip.supported = 1;
        snprintf(zip.note, sizeof(zip.note), "Replaces Mine.");
        forever_menu_select(&menu);
        forever_menu_addon_zip(&menu, &zip);
        assert(menu.page == FOREVER_MENU_ADDON_CONFIRM && !menu.confirmation_selected);
        forever_menu_render(&menu, text, sizeof(text));
        {
            unsigned line = 0;
            for (const char *at = text; at < strstr(text, "> Cancel"); at++) line += *at == '\n';
            assert(line == FOREVER_MENU_LINE_CANCEL);
        }
        assert(strstr(text, "Install from ZIP?") && strstr(text, "Mine 1.0") && strstr(text, " File: My addon.zip\n") && strstr(text, "Replaces Mine."));
        forever_menu_move(&menu, 1);
        result = forever_menu_select(&menu);
        assert(result.command == FOREVER_MENU_COMMAND_ADDONS_INSTALL_ZIP);
        assert(!strcmp(result.key, "f|My addon.zip"));
        menu.addon_loading = 0;
        /* Leaving the tab takes the question back, also after returning to it. */
        forever_menu_select(&menu);
        forever_menu_addon_button(&menu, FOREVER_ADDON_LEFT);
        forever_menu_addon_button(&menu, FOREVER_ADDON_RIGHT);
        forever_menu_addon_zip(&menu, &zip);
        assert(menu.page == FOREVER_MENU_ADDON_PAGE && !menu.addon_loading);
        forever_menu_addon_button(&menu, FOREVER_ADDON_RIGHT);
        assert(menu.addon_tab == FOREVER_ADDON_INSTALLED);
        forever_menu_addon_zip(&menu, &zip);
        assert(menu.page == FOREVER_MENU_ADDON_PAGE);
    }

    for (size_t i = 0; i < menu.addon_lists[FOREVER_ADDON_INSTALLED].count; i++)
        strcpy(menu.addon_installed_rows[i].removal, "12ab");
    result = forever_menu_addon_button(&menu, FOREVER_ADDON_R3);
    assert(result.command == FOREVER_MENU_COMMAND_NONE);
    assert(menu.page == FOREVER_MENU_ADDON_CONFIRM && !menu.confirmation_selected);
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, " Your settings for it stay.\n"));
    menu.addon_confirm.modules = 1;
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, " Its module is removed too. Your settings stay.\n"));
    menu.addon_confirm.modules = 7;
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, " Its 7 modules are removed too. Your settings stay.\n"));
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_NONE);
    forever_menu_addon_button(&menu, FOREVER_ADDON_R3);
    forever_menu_move(&menu, 1);
    /* The question keeps its subject when the list below it changes. */
    static struct forever_addon_row before[FOREVER_ADDON_INSTALLED_ROWS];
    memcpy(before, menu.addon_installed_rows, sizeof(before));
    for (size_t i = 0; i < menu.addon_lists[FOREVER_ADDON_INSTALLED].count; i++)
        strcpy(menu.addon_installed_rows[i].key, "cat:other");
    result = forever_menu_select(&menu);
    memcpy(menu.addon_installed_rows, before, sizeof(before));
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_REMOVE && !strcmp(result.key, "12ab|cat:beta"));

    /* A list of the last run is gone when the first real one cannot be read. */
    {
        static struct forever_addon_snapshot old, failed;
        static struct forever_menu_state copy;
        copy = menu;
        old.tab = failed.tab = FOREVER_ADDON_INSTALLED;
        old.partial = old.saved = 1;
        add_row(&old, "cat:old", "Old", "")->update_available = 1;
        copy.addon_loading = 1;
        copy.page = FOREVER_MENU_ADDON_PAGE;
        forever_menu_addon_snapshot(&copy, &old);
        assert(copy.addon_count == 1 && copy.addon_loading);
        assert(forever_menu_addon_button(&copy, FOREVER_ADDON_SQUARE).command == FOREVER_MENU_COMMAND_NONE);
        failed.failed = 1;
        forever_menu_addon_snapshot(&copy, &failed);
        assert(!copy.addon_loading && !copy.addon_count);
        assert(forever_menu_addon_button(&copy, FOREVER_ADDON_SQUARE).command == FOREVER_MENU_COMMAND_NONE);
        /* But a real one stays when a later check fails. */
        old.partial = old.saved = 0;
        forever_menu_addon_snapshot(&copy, &old);
        forever_menu_addon_snapshot(&copy, &failed);
        assert(copy.addon_count == 1);
    }

    /* Another WoW: the old lists go at once, a late one of the old WoW is not kept. */
    menu.addon_loading = 0;
    result = forever_menu_addon_button(&menu, FOREVER_ADDON_R2);
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_REFRESH && result.channel == 1);
    assert(!menu.addon_count && !menu.addon_lists[FOREVER_ADDON_FIND].loaded);
    snapshot.tab = FOREVER_ADDON_INSTALLED;
    snapshot.channel = 1;
    snapshot.partial = 0;
    forever_menu_addon_snapshot(&menu, &snapshot);
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "WoW Classic Era") && menu.addon_count == 1);

    result = forever_menu_back(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_CLOSE);
    assert(menu.page == FOREVER_MENU_MAIN && menu.selected == FOREVER_MENU_ADDONS && !menu.status[0]);
    /* Opened again, everything is there before the service answers. */
    result = forever_menu_select(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_OPEN && result.channel == 1);
    assert(menu.addon_count == 1 && menu.addon_loading);
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_NONE); /* look, do not act */
    {
        static struct forever_menu_state changing;
        changing = menu;
        changing.addon_loading = FOREVER_ADDON_CHANGES;
        snprintf(changing.status, sizeof(changing.status), "Updating addon... 40%%");
        forever_menu_move(&changing, 1); /* looking around hides no progress */
        forever_menu_click_line(&changing, FOREVER_MENU_LINE_ADDON_FIRST, -1);
        assert(!strcmp(changing.status, "Updating addon... 40%"));
        forever_menu_back(&changing);
        assert(strstr(changing.status, "Addon change in progress."));
    }
    result = forever_menu_back(&menu); /* only the lists were read */
    assert(!menu.status[0]);
    result = forever_menu_back(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_CLOSE);

    forever_menu_open(&menu, &values);
    result = forever_menu_click_line(&menu, FOREVER_MENU_LINE_UNINSTALL, -1);
    assert(result.command == FOREVER_MENU_COMMAND_NONE);
    assert(menu.page == FOREVER_MENU_CONFIRM_UNINSTALL && menu.confirmation_selected == 0);
    result = forever_menu_back(&menu);
    assert(result.command == FOREVER_MENU_COMMAND_NONE && menu.page == FOREVER_MENU_MAIN);
    result = forever_menu_click_line(&menu, FOREVER_MENU_LINE_ADDONS, -1);
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_OPEN);

    forever_menu_open(&menu, &values);
    result = forever_menu_click_line(&menu, FOREVER_MENU_LINE_FRAME_GENERATION, -1);
    assert(result.command == FOREVER_MENU_COMMAND_SET_FRAME_GENERATION && !result.enabled);
    forever_menu_commit(&menu, result.command, result.enabled);
    assert(menu.values.frame_generation == FOREVER_FG_OFF);
}

static void test_right_stick(void)
{
    struct forever_menu_stick stick = {0};
    assert(!forever_menu_stick_step(&stick, FOREVER_MENU_MAIN, 128, 1, 0));
    assert(!forever_menu_stick_step(&stick, FOREVER_MENU_MAIN, 180, 1, 0)); /* not far enough */
    assert(forever_menu_stick_step(&stick, FOREVER_MENU_MAIN, 255, 1, 1000) == 1);
    assert(!forever_menu_stick_step(&stick, FOREVER_MENU_MAIN, 255, 1, 350999));
    assert(forever_menu_stick_step(&stick, FOREVER_MENU_MAIN, 255, 1, 351000) == 1);
    assert(!forever_menu_stick_step(&stick, FOREVER_MENU_MAIN, 180, 1, 460999)); /* still held */
    assert(forever_menu_stick_step(&stick, FOREVER_MENU_MAIN, 180, 1, 461000) == 1);
    assert(forever_menu_stick_step(&stick, FOREVER_MENU_MAIN, 0, 1, 462000) == -1);
    assert(!forever_menu_stick_step(&stick, FOREVER_MENU_MAIN, 128, 1, 463000));
    assert(forever_menu_stick_step(&stick, FOREVER_MENU_MAIN, 0, 1, 464000) == -1);
    /* R3, the keyboard or a closed menu: only after it was let go. */
    assert(!forever_menu_stick_step(&stick, FOREVER_MENU_MAIN, 0, 0, 465000));
    assert(!forever_menu_stick_step(&stick, FOREVER_MENU_MAIN, 0, 1, 9000000));
    assert(!forever_menu_stick_step(&stick, FOREVER_MENU_MAIN, 128, 1, 9000001));
    assert(forever_menu_stick_step(&stick, FOREVER_MENU_MAIN, 0, 1, 9000002) == -1);
    /* Held while a question opens: it stays on Cancel, and so on the way back. */
    static const enum forever_menu_page pages[] = {
        FOREVER_MENU_CONFIRM_RESET_SETTINGS, FOREVER_MENU_ADDON_CONFIRM, FOREVER_MENU_MAIN};
    for (size_t i = 0; i < sizeof(pages) / sizeof(pages[0]); i++)
    {
        assert(!forever_menu_stick_step(&stick, pages[i], 0, 1, 20000000));
        assert(!forever_menu_stick_step(&stick, pages[i], 0, 1, 30000000));
        assert(!forever_menu_stick_step(&stick, pages[i], 128, 1, 30000001));
        assert(forever_menu_stick_step(&stick, pages[i], 0, 1, 30000002) == -1);
    }
}

static void test_wago_menu(void)
{
    static struct forever_menu_state menu;
    static struct forever_addon_snapshot snapshot = {.tab = FOREVER_ADDON_INSTALLED};
    char text[FOREVER_MENU_TEXT_BYTES];
    static const char *const labels[] = {"not set", "set", "set (not checked)", "rejected"};
    forever_menu_init(&menu);
    menu.page = FOREVER_MENU_ADDON_PAGE;
    for (int status = FOREVER_WAGO_NOT_SET; status <= FOREVER_WAGO_REJECTED; status++)
    {
        snapshot.wago_status = status;
        forever_menu_addon_snapshot(&menu, &snapshot);
        forever_menu_render(&menu, text, sizeof(text));
        /* No key, no row. */
        assert(!strstr(text, "Wago key") == (status == FOREVER_WAGO_NOT_SET));
        assert(status == FOREVER_WAGO_NOT_SET || strstr(text, labels[status]));
    }
    for (int tab = FOREVER_ADDON_INSTALLED + 1; tab < FOREVER_ADDON_TAB_COUNT; tab++)
    {
        forever_menu_addon_button(&menu, FOREVER_ADDON_RIGHT);
        forever_menu_render(&menu, text, sizeof(text));
        assert(!strstr(text, "Wago key"));
        menu.addon_loading = 0;
    }
    forever_menu_addon_button(&menu, FOREVER_ADDON_RIGHT);
    forever_menu_move(&menu, -1);
    assert(menu.addon_selected == menu.addon_count);
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_NONE);
    assert(menu.page == FOREVER_MENU_WAGO_KEY);
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "Type key") && strstr(text, "Read from file") && strstr(text, "Remove key"));
    assert(strstr(text, "Wago Patreon supporters get a key: addons.wago.io/patreon"));
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_WAGO_IME);
    menu.page = FOREVER_MENU_WAGO_KEY;
    forever_menu_move(&menu, 1);
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_WAGO_FILE);
    menu.page = FOREVER_MENU_WAGO_KEY;
    forever_menu_move(&menu, 1);
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_WAGO_REMOVE);
    menu.page = FOREVER_MENU_WAGO_KEY;
    assert(forever_menu_back(&menu).command == FOREVER_MENU_COMMAND_NONE);
    assert(menu.page == FOREVER_MENU_ADDON_PAGE);
    snapshot.wago_status = FOREVER_WAGO_NOT_CHECKED;
    snprintf(snapshot.message, sizeof(snapshot.message), "Wago key saved.");
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(!strcmp(menu.status, "Wago key saved."));
    forever_menu_addon_error(&menu, "Wago rejected this key.");
    assert(menu.wago_status == FOREVER_WAGO_REJECTED);
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "Wago key\trejected"));
    snapshot.wago_status = FOREVER_WAGO_NOT_SET;
    snprintf(snapshot.message, sizeof(snapshot.message), "Wago key removed.");
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(!strcmp(menu.status, "Wago key removed."));
    /* Nothing to choose, also not by moving or clicking. */
    forever_menu_move(&menu, 1);
    forever_menu_move(&menu, -1);
    forever_menu_select(&menu);
    forever_menu_click_line(&menu, FOREVER_MENU_LINE_WAGO, -1);
    assert(menu.page == FOREVER_MENU_ADDON_PAGE && !menu.addon_selected);
    /* The key goes while its row is selected; the list has more than a page. */
    snapshot.message[0] = 0;
    for (int i = 0; i < 15; i++)
    {
        char key[16];
        snprintf(key, sizeof(key), "addon%d", i);
        add_row(&snapshot, key, key, "");
    }
    snapshot.wago_status = FOREVER_WAGO_SET;
    forever_menu_addon_snapshot(&menu, &snapshot);
    menu.addon_selected = menu.addon_scroll = 0;
    forever_menu_move(&menu, -1);
    assert(menu.addon_selected == 15);
    forever_menu_move(&menu, -1);
    assert(menu.addon_selected == 14 && menu.addon_scroll == 3); /* twelve rows and the key */
    forever_menu_move(&menu, 1);
    {
        static struct forever_addon_snapshot find = {.tab = FOREVER_ADDON_FIND};
        forever_menu_addon_snapshot(&menu, &find); /* another list says so */
        assert(menu.addon_selected == 14);
    }
    forever_menu_move(&menu, 1);
    assert(menu.addon_selected == 0);
    /* An addon that needs the key asks for it, wherever it is listed. */
    snapshot.wago_status = FOREVER_WAGO_NOT_SET;
    snapshot.rows[0].needs_key = snapshot.rows[0].check_failed = 1;
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_NONE);
    assert(menu.page == FOREVER_MENU_WAGO_KEY);
    assert(forever_menu_click_line(&menu, 5, -1).command == FOREVER_MENU_COMMAND_WAGO_FILE);
}

/* The byte of the tab line at which `label` begins, and which line that is. */
static int tab_offset(const struct forever_menu_state *menu, const char *label)
{
    char text[FOREVER_MENU_TEXT_BYTES], *line = text, *end;
    forever_menu_render(menu, text, sizeof(text));
    for (int i = 0; i < FOREVER_MENU_LINE_ADDON_TABS; i++) line = strchr(line, '\n') + 1;
    end = strchr(line, '\n');
    *end = 0;
    assert(strstr(line, label));
    return (int)(strstr(line, label) - line);
}

static void click(struct forever_menu_state *menu, const char *label, enum forever_addon_tab tab)
{
    int begin = tab_offset(menu, label), length = (int)strlen(label);
    static struct forever_menu_state copy;
    copy = *menu;
    forever_menu_click_line(&copy, FOREVER_MENU_LINE_ADDON_TABS, begin + length - 1);
    assert(copy.addon_tab == tab);
    copy = *menu;
    forever_menu_click_line(&copy, FOREVER_MENU_LINE_ADDON_TABS, begin + length);
    assert(copy.addon_tab == menu->addon_tab); /* the gap */
    forever_menu_click_line(&copy, FOREVER_MENU_LINE_ADDON_TABS, begin - 1);
    forever_menu_click_line(&copy, FOREVER_MENU_LINE_ADDON_TABS, -1);
    assert(copy.addon_tab == menu->addon_tab);
    struct forever_menu_result result = forever_menu_click_line(menu, FOREVER_MENU_LINE_ADDON_TABS, begin);
    assert((result.command == FOREVER_MENU_COMMAND_ADDONS_LIST_ZIPS) == (tab == FOREVER_ADDON_ZIPS));
}

static void installed(struct forever_addon_snapshot *snapshot, int count, unsigned updates, int checking)
{
    memset(snapshot, 0, sizeof(*snapshot));
    for (int i = 0; i < count; i++)
    {
        char key[16];
        struct forever_addon_row *row;
        snprintf(key, sizeof(key), "a%02d", i);
        row = add_row(snapshot, key, key, "");
        row->update_available = updates >> i & 1;
        row->checking = i == checking;
    }
}

static void test_addon_book(void)
{
    static struct forever_menu_state menu;
    static struct forever_addon_snapshot snapshot, find;
    char text[FOREVER_MENU_TEXT_BYTES];
    struct forever_menu_result result;
    forever_menu_init(&menu);
    menu.page = FOREVER_MENU_ADDON_PAGE;
    installed(&snapshot, 20, 1u << 3 | 1u << 7 | 1u << 9, -1);
    snprintf(snapshot.rows[3].version, sizeof(snapshot.rows[3].version), "1.0");
    snprintf(snapshot.rows[3].new_version, sizeof(snapshot.rows[3].new_version), "1.1");
    forever_menu_addon_snapshot(&menu, &snapshot);
    /* Those with an update first, each part in the service's order. */
    assert(!strcmp(row_name(&menu, 0), "a03") && !strcmp(row_name(&menu, 1), "a07") &&
           !strcmp(row_name(&menu, 2), "a09") && !strcmp(row_name(&menu, 3), "a00") &&
           !strcmp(row_name(&menu, 6), "a04") && !strcmp(row_name(&menu, 19), "a19"));
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "[Installed (3 updates)]"));
    {
        /* Everything about the selected one is on the right page. */
        const char *left = strstr(text, "\n\f\n"), *right = strstr(left + 1, "\n\f\n"),
                   *end = strstr(right + 1, "\n\f\n");
        assert(left && right && end);
        assert(strstr(left, "> a03\t") < right && strstr(right, " a03\n") < end);
        assert(strstr(right, " Version\t1.0\n New version\t1.1\n Source\t"));
    }

    /* Updated one after the other: always on to the next. */
    menu.addon_selected = 1;
    result = forever_menu_addon_button(&menu, FOREVER_ADDON_SQUARE);
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_UPDATE && !strcmp(result.key, "a07"));
    installed(&snapshot, 20, 1u << 3 | 1u << 9, 7); /* what it is now is not known yet */
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(!strcmp(forever_menu_addon_row(&menu, menu.addon_selected)->key, "a07"));
    installed(&snapshot, 20, 1u << 3 | 1u << 9, -1);
    snapshot.partial = 1;
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(!strcmp(forever_menu_addon_row(&menu, menu.addon_selected)->key, "a09"));
    forever_menu_addon_button(&menu, FOREVER_ADDON_SQUARE);
    installed(&snapshot, 20, 1u << 3, -1);
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(!strcmp(forever_menu_addon_row(&menu, menu.addon_selected)->key, "a03") && !menu.addon_scroll);
    /* Not after a failure. */
    installed(&snapshot, 20, 1u << 3 | 1u << 9, -1);
    forever_menu_addon_snapshot(&menu, &snapshot);
    forever_menu_addon_button(&menu, FOREVER_ADDON_SQUARE);
    forever_menu_addon_error(&menu, "Failed.");
    assert(!menu.addon_updating[0]);
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(!strcmp(forever_menu_addon_row(&menu, menu.addon_selected)->key, "a03"));
    /* Nor when the addon is gone, or what it is now could not be found out. */
    for (int i = 0; i < 2; i++)
    {
        static struct forever_menu_state copy;
        copy = menu;
        forever_menu_addon_button(&copy, FOREVER_ADDON_SQUARE);
        installed(&snapshot, 20, 1u << 9, -1);
        if (i) snprintf(snapshot.rows[3].key, sizeof(snapshot.rows[3].key), "other");
        else snapshot.rows[3].check_failed = 1;
        forever_menu_addon_snapshot(&copy, &snapshot);
        assert(!copy.addon_updating[0]);
        assert(!strcmp(forever_menu_addon_row(&copy, copy.addon_selected)->key, i ? "a09" : "a03"));
        /* The Wago key was clicked meanwhile. */
        installed(&snapshot, 20, 1u << 9, -1);
        copy = menu;
        copy.wago_status = snapshot.wago_status = FOREVER_WAGO_SET;
        forever_menu_addon_button(&copy, FOREVER_ADDON_SQUARE);
        forever_menu_click_line(&copy, FOREVER_MENU_LINE_WAGO, -1);
        assert(!copy.addon_updating[0]);
        forever_menu_addon_snapshot(&copy, &snapshot);
        assert(copy.addon_selected == copy.addon_count);
    }
    /* Not when the user went elsewhere meanwhile. */
    forever_menu_addon_button(&menu, FOREVER_ADDON_SQUARE);
    for (int i = 0; i < 4; i++) forever_menu_move(&menu, 1);
    snprintf(text, sizeof(text), "%s", forever_menu_addon_row(&menu, menu.addon_selected)->key);
    installed(&snapshot, 20, 1u << 9, -1);
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(!strcmp(forever_menu_addon_row(&menu, menu.addon_selected)->key, text));
    /* The last one: it stays selected. */
    menu.addon_selected = 0;
    forever_menu_addon_button(&menu, FOREVER_ADDON_SQUARE);
    installed(&snapshot, 20, 0, -1);
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(!strcmp(forever_menu_addon_row(&menu, menu.addon_selected)->key, "a09"));

    /* Every tab is found again as it was left, whatever changed meanwhile. */
    menu.addon_selected = 16;
    menu.addon_scroll = 5;
    find.tab = FOREVER_ADDON_FIND;
    for (int i = 0; i < 30; i++)
    {
        char key[16];
        snprintf(key, sizeof(key), "f%02d", i);
        add_row(&find, key, key, "")->modules = i == 20 ? 2 : 0;
    }
    add_row(&find, "f20:part", "part", "")->part = 1;
    click(&menu, "Find", FOREVER_ADDON_FIND);
    forever_menu_addon_snapshot(&menu, &find);
    menu.addon_selected = 21;
    menu.addon_scroll = 15;
    assert(!strcmp(row_name(&menu, 21), "f20"));
    forever_menu_select(&menu);
    assert(menu.addon_suite[0]);
    click(&menu, "Installed", FOREVER_ADDON_INSTALLED);
    assert(menu.addon_selected == 16 && menu.addon_scroll == 5 && !menu.addon_suite[0]);
    installed(&snapshot, 20, 1u << 18, -1);
    click(&menu, "ZIP files", FOREVER_ADDON_ZIPS);
    forever_menu_addon_snapshot(&menu, &snapshot);
    click(&menu, "Find", FOREVER_ADDON_FIND);
    assert(!strcmp(row_name(&menu, menu.addon_selected), "f20") && menu.addon_scroll == 15);
    forever_menu_select(&menu);
    menu.addon_typing = 1;
    forever_menu_back(&menu);
    assert(!menu.addon_typing);
    assert(menu.addon_selected == 21 && menu.addon_scroll == 15 && !menu.addon_suite[0]);
    click(&menu, "Installed (1 update)", FOREVER_ADDON_INSTALLED);
    assert(!strcmp(row_name(&menu, menu.addon_selected), "a16"));
    click(&menu, "Find", FOREVER_ADDON_FIND);
    installed(&snapshot, 10, 0, -1); /* its addon is gone: near where it was */
    forever_menu_addon_snapshot(&menu, &snapshot);
    forever_menu_addon_button(&menu, FOREVER_ADDON_LEFT);
    assert(menu.addon_selected == 9 && !menu.addon_scroll);
    /* The open tab is no other tab. */
    assert(forever_menu_click_line(&menu, FOREVER_MENU_LINE_ADDON_TABS, 1).command ==
           FOREVER_MENU_COMMAND_NONE && menu.addon_selected == 9);

    /* The buttons are those of the page. */
    assert(strstr(forever_menu_footer(&menu), "Update all") && !strstr(forever_menu_footer(&menu), "Details"));
    forever_menu_addon_button(&menu, FOREVER_ADDON_LEFT);
    assert(strstr(forever_menu_footer(&menu), "Look again"));
    menu.page = FOREVER_MENU_CONFIRM_EXIT;
    assert(strstr(forever_menu_footer(&menu), "Select"));
    menu.page = FOREVER_MENU_ADDON_PAGE;
}

/* One request to GitHub: `body` with `status`, or no answer at all. */
static int update_check(const char *body, int status, struct forever_release *release)
{
    const char *step;
    char path[1024], other[1100];
    struct forever_download observe = download_case(body);
    struct forever_download download = {.canceled = observe.canceled, .request = observe.request};
    download_http.length = strlen(body);
    download_http.chunk = 7;
    download_http.status = status;
    make_path(path, sizeof(path), "state/latest-release.txt");
    int result = forever_update_check(path, &download, release, &step);
    assert(download_http.created == 1 && !strcmp(download_http.urls[0], FOREVER_UPDATE_URL));
    snprintf(other, sizeof(other), "%s.reply", path);
    assert(access(other, F_OK));
    snprintf(other, sizeof(other), "%s.part", path);
    assert(access(other, F_OK));
    return result;
}

static void test_update_check(void)
{
    static const char answer[] = "{\"url\":\"x\",\"body\":\"\\\"tag_name\\\":\\\"9.9\\\"\",\"author\":{\"tag_name\":\"8.8\"},\"tag_name\" : \"2.0.4\",\"name\":\"n\"}";
    static const char *const bad[] = {"", "{}", "{\"tag_name\"}", "{\"tag_name\":null}", "{\"tag_name\":\"2.0",
        "{\"tag_name\":\"\"}", "{\"tag_name\":\"2.0 now\"}", "{\"tag_name\":\"9.9\"", "{\"tag_name\":\"...\"}", "{\"tag_name\":\"2\"}",
        "{\"a\":{\"tag_name\":\"9.9\"}}", "[{\"tag_name\":\"9.9\"}]", "{\"a\":\"tag_name\"}", "{\"tag_name\":\"9.9\"]", "{\"tag_name\":\"9.9\"}x", "{\"tag_name\":\"1.11111111111111111111111\"}"};
    struct forever_release release;
    char path[1024], version[24];
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) assert(forever_update_parse(bad[i], &release));
    make_path(path, sizeof(path), "state/latest-release.txt");
    forever_update_load(path, version);
    assert(!version[0]);
    put("state/other", "");
    /* Every time; without an answer what is known stays. */
    for (int again = 0; again < 2; again++)
        assert(!update_check(answer, 200, &release) && !strcmp(release.version, "2.0.4"));
    assert(text_is("state/latest-release.txt", "2.0.4\n"));
    assert(update_check("{}", 403, &release) && update_check("{}", 200, &release));
    forever_update_load(path, version);
    assert(!strcmp(version, "2.0.4"));
    /* A damaged file, and that of 2.0.5 and before. */
    static const char *const other[] = {"what?", "<b>\n", "1798000000 2.0.4\n", "\n2.0.4"};
    for (size_t i = 0; i < sizeof(other) / sizeof(other[0]); i++)
    {
        put("state/latest-release.txt", other[i]);
        forever_update_load(path, version);
        assert(!version[0]);
    }
}

/* What is installed: the one PPSA99030.zip among the release's own files. */
static void test_update_release(void)
{
#define DIGEST "85141e0d2f3b7fbff23a509a13bb0ca677962f563bf6550cf5a22e392b440fcf"
#define ASSET(name, size, digest) "{\"url\":\"x\",\"name\":\"" name "\",\"label\":null,\"uploader\":{\"name\":\"PPSA99030.zip\",\"size\":1}," \
    "\"size\": " size ",\"digest\":" digest "}"
#define RELEASE(assets) "{\"name\":\"PPSA99030.zip\",\"size\":7,\"tag_name\":\"2.0.5\",\"assets\": [" assets "],\"body\":\"a \\\" }\"}"
    static const struct { const char *json; uint64_t size; } cases[] = {
        {RELEASE(ASSET("PPSA99030.files", "0", "null") "," ASSET("PPSA99030.zip", "5", "\"sha256:" DIGEST "\"")), 5},
        {RELEASE(ASSET("PPSA99030.files", "7", "\"sha256:" DIGEST "\"")), 0},
        {RELEASE(ASSET("PPSA99030.zip.sha256", "80", "\"sha256:" DIGEST "\"") "," ASSET("PPSA99030.zip", "390846462", "\"sha256:" DIGEST "\"")), 390846462},
        {RELEASE(ASSET("PPSA99030.zip", "5", "\"sha256:" DIGEST "\"")), 5},
        {RELEASE(""), 0},
        {RELEASE(ASSET("other.zip", "5", "\"sha256:" DIGEST "\"")), 0},
        {RELEASE(ASSET("PPSA99030.zip", "5", "null")), 0},
        {RELEASE(ASSET("PPSA99030.zip", "5", "\"sha512:" DIGEST "\"")), 0},
        {RELEASE(ASSET("PPSA99030.zip", "5", "\"sha256:" DIGEST "0\"")), 0},
        {RELEASE(ASSET("PPSA99030.zip", "-5", "\"sha256:" DIGEST "\"")), 0},
        {RELEASE(ASSET("PPSA99030.zip", "99999999999999999999999", "\"sha256:" DIGEST "\"")), 0},
        {RELEASE(ASSET("PPSA99030.zip", "2147483649", "\"sha256:" DIGEST "\"")), 0},
        {RELEASE(ASSET("PPSA99030.zip", "5", "\"sha256:" DIGEST "\"") "," ASSET("PPSA99030.zip", "6", "\"sha256:" DIGEST "\"")), 0},
        {"{\"tag_name\":\"2.0.5\",\"other\":[" ASSET("PPSA99030.zip", "5", "\"sha256:" DIGEST "\"") "]}", 0},
        {"{\"tag_name\":\"2.0.5\"}", 0}};
    struct forever_release release;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        assert(!forever_update_parse(cases[i].json, &release));
        assert(!strcmp(release.version, "2.0.5") && release.archive.size == cases[i].size);
        if (release.archive.size) assert(!strcmp(release.archive.sha256, DIGEST));
        /* Cut off anywhere it is no answer. */
        char cut[2048];
        for (size_t length = 0; length < strlen(cases[i].json); length++)
        {
            snprintf(cut, sizeof(cut), "%.*s", (int)length, cases[i].json);
            assert(forever_update_parse(cut, &release));
        }
    }
    /* The index beside it, in any order; two of them are none. */
#define ZIP_FILE ASSET("PPSA99030.zip", "5", "\"sha256:" DIGEST "\"")
#define INDEX_FILE ASSET("PPSA99030.files", "7", "\"sha256:" DIGEST "\"")
    assert(!forever_update_parse(RELEASE(ZIP_FILE "," INDEX_FILE), &release));
    assert(release.archive.size == 5 && release.index.size == 7 && !strcmp(release.index.sha256, DIGEST));
    assert(!forever_update_parse(RELEASE(INDEX_FILE "," ZIP_FILE), &release));
    assert(release.archive.size == 5 && release.index.size == 7);
    assert(!forever_update_parse(RELEASE(ZIP_FILE "," INDEX_FILE "," INDEX_FILE), &release));
    assert(release.archive.size == 5 && !release.index.size);
    assert(!forever_update_parse(RELEASE(ZIP_FILE "," ASSET("PPSA99030.files", "8388609", "\"sha256:" DIGEST "\"")), &release));
    assert(release.archive.size == 5 && !release.index.size);
    {
        /* An index is that of one ZIP. */
        char path[1024], header[AW_INDEX_HEADER_BYTES + 1];
        make_path(path, sizeof(path), "state/index");
        memset(header, 'x', sizeof(header));
        memset(header + AW_INDEX_ZIP_HASH, 0x5a, 32);
        char digest[65];
        for (int i = 0; i < 32; i++) memcpy(digest + i * 2, "5a", 3);
        assert(forever_update_index_check(path, digest) == ENOENT && forever_update_index_check(root, digest) == EISDIR);
        assert(!forever_write_file(path, header, sizeof(header)) && !forever_update_index_check(path, digest));
        digest[63] = 'b';
        assert(forever_update_index_check(path, digest) == EBADMSG);
        digest[63] = 'a';
        assert(!forever_write_file(path, header, AW_INDEX_HEADER_BYTES - 1));
        assert(forever_update_index_check(path, digest) == EBADMSG);
    }
    /* Into memory: exactly as many bytes as there may be, and no file. */
    char memory[4] = "???";
    const char *step;
    struct forever_download download = download_case("abc");
    download.size = 0;
    download.sha256 = NULL;
    download.memory = memory;
    download.cap = 3;
    assert(!download_run(&download, &step) && !memcmp(memory, "abc", 4) && download_total == 3);
    assert(text_is("download/model", "old") && !download_syncs && !download_renames);
    download = download_case("abcd");
    download.size = 0;
    download.sha256 = NULL;
    download.memory = memcpy(memory, "???", 4);
    download.cap = 3;
    download_http.length = 4;
    assert(download_run(&download, &step) && !strcmp(memory, "???"));
    download_http.length_type = 1;
}

static void test_new_version(void)
{
    /* This test is built as 12.34.56. */
    static const struct { const char *latest; int shown; } cases[] = {
        {"", 0}, {"12.34.56", 0}, {"12.34.57", 1}, {"12.35", 1}, {"13.0", 1}, {"12.34.6", 0}, {"12.4.99", 0},
        {"9.99.99", 0}, {"12.34", 0}, {"12.34.100", 1}, {"dev", 0}, {"13", 0}, {"13.0-rc1", 0}, {"v13.0", 0},
        {"13.0.1.2", 0}};
    static struct forever_menu_state menu;
    char text[FOREVER_MENU_TEXT_BYTES];
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        struct forever_menu_values values = {0};
        snprintf(values.latest, sizeof(values.latest), "%s", cases[i].latest);
        forever_menu_init(&menu);
        forever_menu_open(&menu, &values);
        forever_menu_render(&menu, text, sizeof(text));
        assert(!strncmp(text, " Forever Launcher 12.34.56\n", 27));
        assert(!strstr(text, "  Update to ") == !cases[i].shown);
        assert(forever_menu_newer(cases[i].latest) == cases[i].shown);
        /* The row is there, or neither the stick nor a click finds it. */
        int seen = 0;
        for (int step = 0; step < 14; step++)
        {
            forever_menu_move(&menu, 1);
            seen += menu.selected == FOREVER_MENU_UPDATE;
        }
        assert(!seen == !cases[i].shown);
        /* It is the first row, above a rule and Addons, where the menu opens. */
        const char *rows = strstr(text, "---\n") + 4, *addons = strstr(text, "> Addons\t");
        assert(addons && strncmp(rows, cases[i].shown ? "  Update to " : "> Addons\t", cases[i].shown ? 12 : 9) == 0);
        if (cases[i].shown) assert(!strncmp(strchr(rows, '\n') + 1, " ---", 4) && !strncmp(addons - 4, "---\n", 4));
        menu.selected = FOREVER_MENU_ADDONS;
        forever_menu_move(&menu, -1);
        assert(menu.selected == (cases[i].shown ? FOREVER_MENU_UPDATE : FOREVER_MENU_EXIT));
        int down = cases[i].shown ? FOREVER_MENU_UPDATE_LINES : 0;
        assert(forever_menu_click_line(&menu, FOREVER_MENU_LINE_HDR + down, 0).command == FOREVER_MENU_COMMAND_SET_HDR);
        assert(forever_menu_click_line(&menu, FOREVER_MENU_LINE_CLOSE + down, 0).command == FOREVER_MENU_COMMAND_CLOSE);
        assert(forever_menu_click_line(&menu, 1, 0).command == FOREVER_MENU_COMMAND_NONE);
        assert(forever_menu_click_line(&menu, 3, 0).command == FOREVER_MENU_COMMAND_NONE);
        assert(menu.page == FOREVER_MENU_MAIN);
        enum forever_menu_command first = forever_menu_click_line(&menu, FOREVER_MENU_LINE_UPDATE, 0).command;
        assert(first == (cases[i].shown ? FOREVER_MENU_COMMAND_NONE : FOREVER_MENU_COMMAND_ADDONS_OPEN));
        assert(menu.page == (cases[i].shown ? FOREVER_MENU_CONFIRM_UPDATE : FOREVER_MENU_ADDON_PAGE));
    }
    /* Cancel is the first answer; Back goes to the row. */
    struct forever_menu_values values = {.latest = "13.0"};
    forever_menu_open(&menu, &values);
    menu.selected = FOREVER_MENU_UPDATE;
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_NONE);
    forever_menu_render(&menu, text, sizeof(text));
    assert(strstr(text, "to 13.0?") && strstr(text, "> Cancel"));
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_NONE && menu.page == FOREVER_MENU_MAIN);
    forever_menu_select(&menu);
    forever_menu_back(&menu);
    assert(menu.page == FOREVER_MENU_MAIN && menu.selected == FOREVER_MENU_UPDATE);
    forever_menu_select(&menu);
    assert(forever_menu_click_line(&menu, FOREVER_MENU_LINE_CONFIRM, 0).command == FOREVER_MENU_COMMAND_UPDATE);
    /* Only an update can be canceled, and only while it goes on. */
    forever_menu_progress(&menu, "Closing Battle.net...");
    assert(forever_menu_back(&menu).command == FOREVER_MENU_COMMAND_NONE);
    menu.updating = 1;
    assert(forever_menu_back(&menu).command == FOREVER_MENU_COMMAND_UPDATE_CANCEL);
    assert(strstr(forever_menu_footer(&menu), "Cancel"));
    forever_menu_notice(&menu, "Update canceled.");
    assert(!menu.updating && forever_menu_back(&menu).command == FOREVER_MENU_COMMAND_CLOSE);
}

/* The question that comes by itself at a start. */
static void test_offered_update(void)
{
    static struct forever_menu_state menu;
    struct forever_menu_values values = {.latest = "13.0"};
    char text[FOREVER_MENU_TEXT_BYTES];
    forever_menu_init(&menu);
    for (int again = 0; again < 2; again++) /* no answer is remembered */
    {
        forever_menu_open(&menu, &values);
        assert(forever_menu_offer_update(&menu));
        forever_menu_render(&menu, text, sizeof(text));
        assert(strstr(text, "to 13.0?") && strstr(text, "> Update"));
        assert(strstr(forever_menu_footer(&menu), "Update") && strstr(forever_menu_footer(&menu), "Not now"));
        assert(forever_menu_back(&menu).command == FOREVER_MENU_COMMAND_CLOSE);
    }
    forever_menu_move(&menu, 1);
    assert(strstr(forever_menu_footer(&menu), "Select"));
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_CLOSE);
    forever_menu_move(&menu, 1);
    assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_UPDATE);
    /* The same question from the row is as it was. */
    forever_menu_open(&menu, &values);
    menu.selected = FOREVER_MENU_UPDATE;
    forever_menu_select(&menu);
    assert(!menu.confirmation_selected && strstr(forever_menu_footer(&menu), "Back"));
    assert(forever_menu_back(&menu).command == FOREVER_MENU_COMMAND_NONE && menu.page == FOREVER_MENU_MAIN);
    snprintf(values.latest, sizeof(values.latest), "12.34.56");
    forever_menu_open(&menu, &values);
    assert(!forever_menu_offer_update(&menu) && menu.page == FOREVER_MENU_MAIN);
}

/* Triangle searches from anywhere in Find; L3 goes to the top, and to the end. */
static void test_addon_shortcuts(void)
{
    static struct forever_menu_state menu;
    static struct forever_addon_snapshot snapshot;
    char key[32], name[32];
    memset(&snapshot, 0, sizeof(snapshot));
    snapshot.tab = FOREVER_ADDON_FIND;
    for (int i = 0; i < 60; i++)
    {
        snprintf(key, sizeof(key), "cat:a%02d", i);
        snprintf(name, sizeof(name), "Addon %02d", i);
        add_row(&snapshot, key, name, "One of many.");
    }
    add_row(&snapshot, "cat:s", "Suite", "Everything.")->modules = 1;
    add_row(&snapshot, "cat:s:Two", "Suite: Two", "Second.")->part = 1;
    open_find(&menu, &snapshot);
    assert(menu.addon_count == 62);
    menu.addon_selected = 40;
    assert(forever_menu_addon_button(&menu, FOREVER_ADDON_TRIANGLE).command == FOREVER_MENU_COMMAND_ADDONS_SEARCH_IME);
    assert(!menu.addon_selected && !menu.addon_scroll);
    assert(forever_menu_addon_button(&menu, FOREVER_ADDON_L3).command == FOREVER_MENU_COMMAND_NONE);
    assert(menu.addon_selected == 61 && menu.addon_scroll);
    forever_menu_addon_button(&menu, FOREVER_ADDON_L3);
    assert(!menu.addon_selected && !menu.addon_scroll);
    menu.addon_selected = 30;
    forever_menu_addon_button(&menu, FOREVER_ADDON_L3);
    assert(!menu.addon_selected);
    /* Out of a suite's modules, and while something is installed. */
    menu.addon_selected = 61;
    forever_menu_select(&menu);
    assert(menu.addon_suite[0]);
    menu.addon_loading = 1;
    assert(forever_menu_addon_button(&menu, FOREVER_ADDON_TRIANGLE).command == FOREVER_MENU_COMMAND_ADDONS_SEARCH_IME);
    assert(!menu.addon_suite[0] && !menu.addon_selected && menu.addon_count == 62);
    /* What was searched for is still there to be changed. */
    menu.addon_loading = 0;
    assert(forever_menu_find_set_query(&menu, "Addon 1"));
    menu.addon_selected = 5;
    forever_menu_addon_button(&menu, FOREVER_ADDON_TRIANGLE);
    assert(!strcmp(menu.addon_query, "Addon 1") && !menu.addon_selected);
    /* Nothing listed. */
    memset(&snapshot, 0, sizeof(snapshot));
    snapshot.tab = FOREVER_ADDON_ZIPS;
    menu.addon_tab = FOREVER_ADDON_ZIPS;
    forever_menu_addon_snapshot(&menu, &snapshot);
    assert(forever_menu_addon_button(&menu, FOREVER_ADDON_L3).command == FOREVER_MENU_COMMAND_NONE);
    /* A heading is no row: not above the first ZIP file, nor below the last. */
    for (int usb = 0; usb < 2; usb++)
    {
        snapshot.count = 0;
        for (int i = 0; i < 3; i++)
        {
            snprintf(key, sizeof(key), "zip:%d", i);
            add_row(&snapshot, key, key, "")->usb = usb;
        }
        forever_menu_addon_snapshot(&menu, &snapshot);
        assert(menu.addon_count == 5);
        menu.addon_selected = 3; /* the third or the second file */
        forever_menu_addon_button(&menu, FOREVER_ADDON_L3);
        assert(!strcmp(row_name(&menu, menu.addon_selected), "zip:0"));
        forever_menu_addon_button(&menu, FOREVER_ADDON_L3);
        assert(!strcmp(row_name(&menu, menu.addon_selected), "zip:2"));
    }
    snapshot.tab = FOREVER_ADDON_INSTALLED;
    installed(&snapshot, 30, 3, 0);
    forever_menu_init(&menu);
    forever_menu_open(&menu, NULL);
    menu.page = FOREVER_MENU_ADDON_PAGE;
    menu.addon_tab = FOREVER_ADDON_INSTALLED;
    forever_menu_addon_snapshot(&menu, &snapshot);
    size_t first = menu.addon_selected;
    assert(forever_menu_addon_row(&menu, first));
    forever_menu_addon_button(&menu, FOREVER_ADDON_L3);
    assert(menu.addon_selected == menu.addon_count - 1 && forever_menu_addon_row(&menu, menu.addon_selected));
    forever_menu_addon_button(&menu, FOREVER_ADDON_L3);
    assert(menu.addon_selected == first);
    /* The Wago key below the list is always in view, and not its end. */
    menu.wago_status = FOREVER_WAGO_NOT_SET + 1;
    forever_menu_addon_button(&menu, FOREVER_ADDON_L3);
    assert(menu.addon_selected == menu.addon_count - 1);
    forever_menu_move(&menu, 1);
    forever_menu_addon_button(&menu, FOREVER_ADDON_L3);
    assert(menu.addon_selected == first);
}

int main(void)
{
    test_offered_update();
    test_addon_shortcuts();
    test_addon_book();
    test_new_version();
    test_voice_language_menu();
    test_reset_menu();
    char command[320];
    snprintf(root, sizeof(root), "/tmp/forever-menu-test-%ld", (long)getpid());
    test_key_rewrite();
    test_update_check();
    test_update_release();
    test_voice_download();
    test_voice_resume();
    test_download_redirects();
    test_download_parts();
    test_mouse_scroll_menu();
    test_touchpad_mouse_menu();
    test_autostart_menu();
    test_voice_menu();
    test_hdr_config();
    test_reset_settings();
    test_deletion_scope();
    test_state_machine();
    test_exit_menu();
    test_find_search_and_github();
    test_wago_menu();
    test_right_stick();
    snprintf(command, sizeof(command), "rm -rf '%s'", root);
    assert(!system(command));
    puts("forever menu helpers/state: PASS");
    return 0;
}

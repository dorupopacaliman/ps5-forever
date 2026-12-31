/* The launcher's side of an update (native-entry.c) with the real helper: the
 * first argument is addon-worker-host, the second an empty folder with the
 * launcher's folder "app", "archive.zip" and its "index" (test-addon-update.py),
 * the third the hash of one of these, and the last says which: "whole" or "parts". */
#include <assert.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "../../addon-worker/protocol.h"

#define PW_WRITEBROKER_ELFLDR_MS 1000
#define FOREVER_UPDATE_PLANNED "/app0/" AW_UPDATE_DIRECTORY "/" AW_UPDATE_PLAN
#define FOREVER_UPDATE_BEGUN "/app0/" AW_UPDATE_DIRECTORY "/" AW_UPDATE_APPLYING
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
enum { PW_WRITEBROKER_SEND_OK, PW_WRITEBROKER_SEND_ELFLDR_UNAVAILABLE, PW_WRITEBROKER_SEND_ERROR = -1 };
struct forever_asset { char sha256[65]; uint64_t size; };
struct forever_update_job { uint64_t before, all; };

static const char *worker, *folder;
static int dead_helper;
static int unavailable, sends, progress, cancel_at = -1, kill_at = -1, restarts;
static pid_t helper;
static int stop_after_send;
static jmp_buf restarted;
static int certain;
static int fetched, fail_part = -1, cancel_part = -1, kill_part = -1; /* the parts of the ZIP */
static uint64_t fetched_bytes;
static void cancel(void);
static int canceled(void);

static int64_t io_now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000ll + now.tv_nsec / 1000000;
}
static void io_log(const char *format, ...) { (void)format; }
static void forever_update_say(const char *what, uint64_t done, uint64_t total)
{
    assert(!strcmp(what, "Preparing the update") && done <= total);
    if (progress == cancel_at) cancel();
    if (progress++ == kill_at) kill(helper, SIGKILL);
}
/* The launcher's download of a part. */
static int forever_update_part(struct forever_update_job *job, const struct forever_asset *part, uint64_t offset)
{
    char path[1024], *bytes = malloc(part->size);
    FILE *file;
    assert(bytes && strlen(part->sha256) == 64 && job->before == fetched_bytes);
    assert(job->before + part->size <= job->all);
    fetched_bytes += part->size;
    snprintf(path, sizeof(path), "%s/archive.zip", folder);
    assert((file = fopen(path, "rb")) && !fseek(file, (long)offset, SEEK_SET));
    assert(fread(bytes, 1, part->size, file) == part->size);
    fclose(file);
    snprintf(path, sizeof(path), "%s/part", folder);
    assert((file = fopen(path, "wb")) && fwrite(bytes, 1, part->size, file) == part->size);
    fclose(file);
    free(bytes);
    if (fetched == cancel_part) cancel();
    if (fetched == kill_part) kill(helper, SIGKILL);
    return fetched++ == fail_part || canceled() ? ECANCELED : 0;
}
/* The ELF loader: the connection is the helper's standard input. */
static int pw_addon_worker_send(unsigned char *startup, int64_t deadline, int *connection, size_t *sent, int *error)
{
    int pair[2];
    (void)deadline;
    sends++;
    *sent = 0;
    *error = ECONNREFUSED;
    if (unavailable && unavailable--) return PW_WRITEBROKER_SEND_ELFLDR_UNAVAILABLE;
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    if (!(helper = fork()))
    {
        dup2(pair[1], 0);
        close(pair[0]);
        close(pair[1]);
        setenv("FOREVER_ADDON_WORKER_UPDATE", folder, 1);
        if (dead_helper) _exit(1);
        execl(worker, worker, (char *)NULL);
        _exit(127);
    }
    close(pair[1]);
    assert(write(pair[0], startup, AW_STARTUP_BYTES) == AW_STARTUP_BYTES);
    memset(startup, 0, AW_STARTUP_BYTES);
    *connection = pair[0];
    *sent = 1;
    if (stop_after_send)
    {
        /* The helper does all of its work, but nobody hears of it. */
        waitpid(helper, NULL, 0);
        shutdown(pair[0], SHUT_RDWR);
    }
    return PW_WRITEBROKER_SEND_OK;
}
static int sceSystemServiceLoadExec(const char *path, const char *const *argv)
{
    assert(!argv && !strcmp(path, "/app0/eboot.bin"));
    restarts++;
    longjmp(restarted, 1);
}
static int test_access(const char *path, int mode)
{
    char mapped[1024];
    assert(!strncmp(path, "/app0/", 6));
    snprintf(mapped, sizeof(mapped), "%s/app/%s", folder, path + 6);
    return access(mapped, mode);
}
#define access test_access
#define usleep(us) ((void)(us))
#include "update-run.inc"
#undef usleep
#undef access

static void cancel(void) { forever_update_installing.canceled = 1; }
static int canceled(void) { return forever_update_installing.canceled; }

static int run(uint32_t command, const struct forever_asset *asset, char *reason, size_t size)
{
    int result;
    struct forever_update_job job = {0};
    progress = sends = fetched = 0;
    fetched_bytes = 0;
    forever_update_installing.canceled = 0;
    memset(reason, 0, size);
    result = pw_update_run(command, asset, &job, reason, size, &certain);
    waitpid(helper, NULL, 0);
    return result;
}

static int planned(void) { return !test_access(FOREVER_UPDATE_PLANNED, F_OK); }

int main(int argc, char **argv)
{
    struct forever_asset release = {0};
    char reason[128], path[1024];
    struct stat info;
    int result, parts;
    uint32_t stage;
    /* After a failure of the parts: what GitHub can be to blame for, and nothing else. */
    static const int whole[] = {-E2BIG, -EBADMSG, EBADMSG, EINVAL, 403, 404, 416, 502, (int)0x80431063};
    static const int not_whole[] = {0, ENOSPC, EIO, EACCES, EROFS, ECANCELED, -ENOSPC, -EIO, -ECANCELED, -EBUSY, -EXDEV,
                                    -EALREADY, -ECONNREFUSED};
    for (size_t i = 0; i < sizeof(whole) / sizeof(whole[0]); i++) assert(forever_update_whole(whole[i]));
    for (size_t i = 0; i < sizeof(not_whole) / sizeof(not_whole[0]); i++) assert(!forever_update_whole(not_whole[i]));
    assert(argc == 5 && strlen(argv[3]) == 64);
    signal(SIGPIPE, SIG_IGN);
    worker = argv[1];
    folder = argv[2];
    memcpy(release.sha256, argv[3], 65);
    parts = !strcmp(argv[4], "parts");
    stage = parts ? AW_UPDATE_STAGE_PARTS : AW_UPDATE_STAGE;
    snprintf(path, sizeof(path), "%s/%s", folder, parts ? "index" : "archive.zip");
    assert(!stat(path, &info));
    release.size = (uint64_t)info.st_size;

    /* Without an update a start goes on at once. */
    sends = 0;
    assert(!pw_update_finish() && !sends);

    unavailable = 10;
    assert(run(stage, &release, reason, sizeof(reason)) == -ECONNREFUSED && sends == 10);
    assert(strstr(reason, "ELF loader") && !certain);
    unavailable = 0;

    release.size++;
    assert(run(stage, &release, reason, sizeof(reason)) == -EBADMSG && strstr(reason, parts ? "list of files" : "damaged") && !planned());
    release.size--;
    release.sha256[63] = release.sha256[63] == '0' ? '1' : '0';
    assert(run(stage, &release, reason, 5) == -EBADMSG && !strcmp(reason, parts ? "read" : "the ")); /* no room for more */
    memcpy(release.sha256, argv[3], 65);

    cancel_at = 3;
    result = run(stage, &release, reason, sizeof(reason));
    assert(result == -ECANCELED && !planned());
    cancel_at = -1;
    kill_at = 3;
    result = run(stage, &release, reason, sizeof(reason));
    assert(result < 0 && strstr(reason, "stopped") && !planned() && !certain);
    kill_at = -1;

    for (int at = 0; parts && at < 4; at++)
    {
        /* A part cannot be had, the user cancels meanwhile, or the helper ends. */
        fail_part = at;
        assert(run(stage, &release, reason, sizeof(reason)) == -ECANCELED && fetched == at + 1 && certain && !planned());
        fail_part = -1;
        cancel_part = at;
        assert(run(stage, &release, reason, sizeof(reason)) == -ECANCELED && fetched == at + 1 && certain && !planned());
        cancel_part = -1;
        kill_part = at;
        assert(run(stage, &release, reason, sizeof(reason)) < 0 && strstr(reason, "stopped") && !certain && !planned());
        kill_part = -1;
    }

    unavailable = 2; /* it was busy */
    assert(!run(stage, &release, reason, sizeof(reason)) && planned() && progress > 20 && sends == 3);
    assert(fetched == (parts ? 4 : 0));

    /* The next start replaces the files and starts again; that one goes on. */
    unavailable = 10; /* or cannot yet: a helper of an earlier start may still be at it */
    assert(pw_update_finish() == -ECONNREFUSED && planned() && !restarts);
    unavailable = 0;
    /* Another helper is at work: Wine must not start beside it. */
    int lock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(AW_UPDATE_PORT),
                                  .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(!bind(lock, (struct sockaddr *)&address, sizeof(address)));
    assert(pw_update_finish() == -EBUSY && planned() && !restarts);
    close(lock);
    /* It finished, but its answer was lost: still a new start, never this one. */
    stop_after_send = 1;
    if (!setjmp(restarted)) assert(!pw_update_finish() && 0);
    stop_after_send = 0;
    assert(restarts == 1 && !planned());
    assert(!pw_update_finish() && restarts == 1);
    waitpid(helper, NULL, 0);

    /* Begun, but it cannot be finished: neither version may start. */
    assert(!run(AW_UPDATE_APPLY, NULL, reason, sizeof(reason)));
    snprintf(path, sizeof(path), "%s/app/" AW_UPDATE_DIRECTORY, folder);
    assert(!mkdir(path, 0755));
    snprintf(path, sizeof(path), "%s/app/" AW_UPDATE_DIRECTORY "/" AW_UPDATE_APPLYING, folder);
    fclose(fopen(path, "w"));
    snprintf(path, sizeof(path), "%s/app/" AW_UPDATE_DIRECTORY "/" AW_UPDATE_PLAN, folder);
    fclose(fopen(path, "w"));
    assert(pw_update_finish() == -EBADMSG && planned() && restarts == 1);
    /* Not begun, and no word from the helper: it may begin at any moment. */
    assert(!unlink(strcat(strcpy(path, folder), "/app/" AW_UPDATE_DIRECTORY "/" AW_UPDATE_APPLYING)));
    dead_helper = 1;
    assert(pw_update_finish() < 0 && planned() && restarts == 1);
    dead_helper = 0;
    /* A damaged plan that was not begun is thrown away, and that is a new start too. */
    if (!setjmp(restarted)) assert(!pw_update_finish() && 0);
    assert(restarts == 2 && !planned() && !pw_update_finish());
    printf("update-run (%s): all tests passed\n", argv[4]);
    return 0;
}

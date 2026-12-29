#include "addonforge-session.h"
#include "addonforge-client.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define CHANGE_TIMEOUT_MS (30 * 60 * 1000)
#define CHANGE_AFTER_CLOSE_MS (12 * 60 * 1000)
#define READY_TIMEOUT_MS 30000
#define SHORT_ATTEMPT_MS 15000

/* What is still to be loaded, in this order. */
enum
{
    LOAD_ZIPS_NOW = 1 << 0,
    LOAD_INSTALLED = 1 << 1,
    LOAD_CATALOG = 1 << 2,
    LOAD_ZIPS = 1 << 3,
    LOAD_UPDATES = 1 << 4,
    LOAD_NEWER_CATALOG = 1 << 5,
    LOAD_ALL = LOAD_INSTALLED | LOAD_CATALOG | LOAD_ZIPS | LOAD_UPDATES | LOAD_NEWER_CATALOG,
    /* The check of what is new may have brought a newer release list. */
    LOAD_AFTER_CHANGE = LOAD_ALL,
};

struct request
{
    enum forever_menu_command command; /* NONE: nothing is asked for */
    unsigned channel;
    unsigned epoch; /* of the page that asked */
    char key[FOREVER_ADDON_KEY_BYTES];
};

static struct
{
    pthread_mutex_t lock;
    pthread_cond_t wake;
    struct addonforge_session_host host;
    int ready, started; /* the host is known, the thread runs */
    int open;           /* the page is open */
    int changing;       /* what the page waits for is being done */
    int mutating;       /* a change is being made */
    unsigned load;
    struct request request; /* a read: OPEN, REFRESH or INSPECT_ZIP */
    struct request change;  /* accepted, so it is made, also when the page closes */
} session = {.lock = PTHREAD_MUTEX_INITIALIZER, .wake = PTHREAD_COND_INITIALIZER};

static atomic_uint epoch;
static atomic_int interrupt_read, abandon_change;
static atomic_int yielded; /* the core had to go: what fails now is done again */

/* The thread's own. */
static struct forever_addon_snapshot snapshot;
static struct forever_addon_install channels[FOREVER_ADDON_CHANNELS];
static size_t channel_count;
static unsigned channel;
static char response[ADDONFORGE_RESPONSE_BYTES];
static char core_token[65], worker_token[65];
static enum forever_wago_key_status wago_status;
static struct addonforge_client client;
static int running;       /* the services run, or may */
static int broken;        /* they could not be stopped: not to be used, only to be stopped */
static int loading;       /* the page waits for an answer */
static int refresh_cut;   /* the core may have a newer catalogue than it could say */
static int channel_ready; /* the core works on the WoW that the page shows */
static char channel_failure[FOREVER_MENU_STATUS_BYTES];
static unsigned seen;        /* the epoch being worked for */
static char result[FOREVER_MENU_STATUS_BYTES]; /* of the last change, shown with the next list */

static long long now_ms(void)
{
    struct timeval time;
    gettimeofday(&time, NULL);
    return (long long)time.tv_sec * 1000 + time.tv_usec / 1000;
}

unsigned addonforge_session_epoch(void)
{
    return atomic_load(&epoch);
}

static int current(void)
{
    return seen == atomic_load(&epoch);
}

static int page_open(void)
{
    int open;
    pthread_mutex_lock(&session.lock);
    open = session.open;
    pthread_mutex_unlock(&session.lock);
    return open;
}

/* The page that is being worked for, not one opened after it. */
static int wanted_still(void)
{
    return page_open() && current();
}

int addonforge_session_retry(int (*attempt)(void *), void *context, unsigned limit_ms, const char *why)
{
    enum { PAUSE_MS = 100, SILENT_MS = 2000 };
    struct timespec from, now;
    int told = 0;
    clock_gettime(CLOCK_MONOTONIC, &from);
    for (;;)
    {
        long long elapsed;
        int error;
        if (!wanted_still()) return -ECANCELED;
        if ((error = attempt(context)) <= 0) return error;
        clock_gettime(CLOCK_MONOTONIC, &now);
        elapsed = (now.tv_sec - from.tv_sec) * 1000LL + (now.tv_nsec - from.tv_nsec) / 1000000;
        if (elapsed >= limit_ms) return -error;
        if (!told && elapsed >= SILENT_MS)
        {
            told = 1;
            session.host.progress(why, seen);
        }
        usleep(PAUSE_MS * 1000);
    }
}

static void explain(int error, char *plain, size_t size)
{
    if (plain[0]) return;
    if (error == -ETIMEDOUT)
        snprintf(plain, size, "The addon service did not answer in time.");
    else if (error == -EAGAIN)
        snprintf(plain, size, "Battle.net is busy. Wait a moment, then reopen Addons.");
    else if (error == -ADDONFORGE_ERROR_STARTING)
        snprintf(plain, size, "Battle.net is still starting. Wait a moment, then reopen Addons.");
    else if (error == -ADDONFORGE_ERROR_ELFLDR)
        snprintf(plain, size, "Could not reach the PS5's ELF loader (port 9021). Start it, then reopen Addons.");
    else
        snprintf(plain, size, "Could not reach the addon service (error %d). Close and reopen Addons.",
                 error < 0 ? -error : error);
}

static int ask(const char *command, const char *arguments, unsigned timeout_ms,
               atomic_int *cancel, char *plain, size_t plain_size)
{
    int error;
    plain[0] = 0;
    client.timeout_ms = timeout_ms;
    client.cancel = cancel;
    error = addonforge_http_command(&client, command, arguments, response, sizeof(response));
    client.cancel = NULL;
    return error ? error : addonforge_response_error(response, plain, plain_size);
}

static void publish_as(const char *failure, int answers)
{
    snapshot.epoch = seen;
    snapshot.partial = !answers;
    snapshot.channel = channel;
    snapshot.channel_count = channel_count;
    memcpy(snapshot.channels, channels, channel_count * sizeof(channels[0]));
    snapshot.failed = failure != NULL;
    snapshot.message[0] = 0;
    if (answers && result[0]) snprintf(snapshot.message, sizeof(snapshot.message), "%s", result);
    else if (failure) snprintf(snapshot.message, sizeof(snapshot.message), "%s", failure);
    addonforge_snapshot_wago_status(&snapshot, wago_status);
    if (!session.host.snapshot(&snapshot) && answers)
    {
        loading = 0;
        result[0] = 0;
    }
}

/* The list in `snapshot`, or why there is none. What is installed ends the
 * page's waiting; the other lists only add to it. */
static void publish(const char *failure)
{
    publish_as(failure, loading && snapshot.tab == FOREVER_ADDON_INSTALLED);
}

static void publish_failure(enum forever_addon_tab tab, const char *failure)
{
    if (atomic_load(&yielded)) return;
    memset(&snapshot, 0, offsetof(struct forever_addon_snapshot, rows));
    snapshot.tab = tab;
    snprintf(snapshot.notice, sizeof(snapshot.notice), "%s", failure);
    publish(failure);
}

struct progress_poll
{
    struct addonforge_client client;
    unsigned epoch;
    atomic_int done;
};

static void *progress_worker(void *argument)
{
    struct progress_poll *poll = argument;
    char answer[1024], message[FOREVER_MENU_STATUS_BYTES], shown[FOREVER_MENU_STATUS_BYTES] = {0};
    long long closed_since = 0;
    poll->client.timeout_ms = 15000;
    poll->client.cancel = &poll->done;
    while (!atomic_load(&poll->done))
    {
        if (!addonforge_http_command(&poll->client, "operation_progress", "{}", answer, sizeof(answer)) &&
            !addonforge_parse_progress(answer, message, sizeof(message)) && message[0] &&
            strcmp(message, shown) && !atomic_load(&poll->done))
        {
            snprintf(shown, sizeof(shown), "%s", message);
            session.host.progress(message, poll->epoch);
        }
        /* The page closed: the change may finish, but not hold the service for good. */
        if (page_open()) closed_since = 0;
        else if (!closed_since) closed_since = now_ms();
        else if (now_ms() - closed_since > CHANGE_AFTER_CLOSE_MS) atomic_store(&abandon_change, 1);
        for (unsigned i = 0; i < 6 && !atomic_load(&poll->done); i++) usleep(50000);
    }
    return NULL;
}

static int change_command(const char *command, const char *arguments, char *plain, size_t plain_size)
{
    struct progress_poll poll = {.client = client, .epoch = seen};
    pthread_t thread;
    int started = !pthread_create(&thread, NULL, progress_worker, &poll), error;
    error = ask(command, arguments, CHANGE_TIMEOUT_MS, &abandon_change, plain, plain_size);
    atomic_store(&poll.done, 1);
    if (started) pthread_join(thread, NULL);
    return error;
}

static int change_wago_key(const struct request *request, char *plain, size_t plain_size)
{
    enum forever_wago_key_status status = FOREVER_WAGO_NOT_SET;
    int error;
    client.timeout_ms = 15000;
    error = request->command == FOREVER_MENU_COMMAND_WAGO_FILE ?
        addonforge_set_wago_key_file(&client, ADDONFORGE_WAGO_KEY_FILE, &status) :
        addonforge_set_wago_key(&client,
            request->command == FOREVER_MENU_COMMAND_WAGO_REMOVE ? "" : request->key, &status);
    if (!error || status == FOREVER_WAGO_REJECTED) wago_status = status;
    snprintf(plain, plain_size, "%s",
             !error ? request->command == FOREVER_MENU_COMMAND_WAGO_REMOVE ?
                 "Wago key removed." : "Wago key saved." :
             error == -EACCES ? "Wago rejected this key." :
             error == -ENOENT && request->command == FOREVER_MENU_COMMAND_WAGO_FILE ?
                 "No wago-key.txt found in C:\\Forever\\Addons." :
             error == -EFBIG ? "Wago key is too long (maximum 256 characters)." :
             error == -EINVAL ? "The Wago key is empty or contains invalid characters." :
             "Could not save the Wago key.");
    return error;
}

static int is_wago(enum forever_menu_command command)
{
    return command == FOREVER_MENU_COMMAND_WAGO_SET || command == FOREVER_MENU_COMMAND_WAGO_FILE ||
           command == FOREVER_MENU_COMMAND_WAGO_REMOVE;
}

/* "<fingerprint>|<file name or key>": does exactly what was agreed to. */
static int agreed_arguments(const char *key, const char *what, const char *agreed,
                            char *arguments, size_t size)
{
    char fingerprint[FOREVER_ADDON_KEY_BYTES];
    const char *name = strchr(key, '|');
    if (!name) return -EINVAL;
    snprintf(fingerprint, sizeof(fingerprint), "%.*s", (int)(name - key), key);
    return addonforge_arguments(arguments, size, what, name + 1, agreed, fingerprint);
}

static void change(const struct request *request)
{
    char arguments[2 * FOREVER_ADDON_KEY_BYTES + 64], plain[FOREVER_MENU_STATUS_BYTES] = {0};
    const char *command = NULL, *done = "Installed", *key = request->key;
    long long started = now_ms();
    int error = 0;
    atomic_store(&abandon_change, 0);
    if (is_wago(request->command))
    {
        error = change_wago_key(request, result, sizeof(result));
        goto done;
    }
    /* The core would still change the WoW it had before. */
    if (!channel_ready)
    {
        snprintf(result, sizeof(result), "%s", channel_failure);
        error = -ENODEV;
        goto done;
    }
    switch (request->command)
    {
    case FOREVER_MENU_COMMAND_ADDONS_INSTALL:
        if (strncmp(key, "cat:", 4)) { error = -EINVAL; break; }
        command = "install_catalog";
        error = addonforge_arguments(arguments, sizeof(arguments), "id", key + 4, NULL, NULL);
        break;
    case FOREVER_MENU_COMMAND_ADDONS_INSTALL_GITHUB:
        command = "install_github";
        error = addonforge_arguments(arguments, sizeof(arguments), "repo", key, NULL, NULL);
        break;
    case FOREVER_MENU_COMMAND_ADDONS_INSTALL_ZIP:
        command = "install_archive";
        error = agreed_arguments(key, "name", "fingerprint", arguments, sizeof(arguments));
        break;
    case FOREVER_MENU_COMMAND_ADDONS_DELETE_ZIP:
        command = "delete_archive";
        error = agreed_arguments(key, "name", "removal", arguments, sizeof(arguments));
        break;
    case FOREVER_MENU_COMMAND_ADDONS_UPDATE:
        command = "update_package";
        done = "Updated";
        error = addonforge_arguments(arguments, sizeof(arguments), "key", key, NULL, NULL);
        break;
    case FOREVER_MENU_COMMAND_ADDONS_REMOVE:
        command = "remove_package";
        done = "Removed";
        error = agreed_arguments(key, "key", "removal", arguments, sizeof(arguments));
        break;
    case FOREVER_MENU_COMMAND_ADDONS_UPDATE_ALL:
        command = "update_all";
        done = "Updated";
        snprintf(arguments, sizeof(arguments), "{}");
        break;
    default:
        error = -EINVAL;
    }
    if (!error) error = change_command(command, arguments, plain, sizeof(plain));
    if (error) explain(error, plain, sizeof(plain));
    else addonforge_result_message(response, done, plain, sizeof(plain));
    snprintf(result, sizeof(result), "%s", plain);
done:
    session.host.log("forever addons change command=%d result=%d ms=%lld detail=%.160s",
                     request->command, error, now_ms() - started, result);
}

/* Returns nonzero when it has to be done again. */
static int inspect_zip(const char *name)
{
    struct forever_addon_zip zip = {.epoch = seen};
    char arguments[2 * FOREVER_ADDON_KEY_BYTES + 32], plain[FOREVER_MENU_STATUS_BYTES] = {0};
    int error = addonforge_arguments(arguments, sizeof(arguments), "name", name, NULL, NULL);
    if (!channel_ready)
    {
        snprintf(plain, sizeof(plain), "%s", channel_failure);
        error = -ENODEV;
    }
    if (!error) error = ask("inspect_archive", arguments, 180000, &interrupt_read, plain, sizeof(plain));
    if (!error) error = addonforge_parse_zip(response, &zip);
    session.host.log("forever addons zip result=%d supported=%d", error, zip.supported);
    if (!current()) return 0;
    if (error && atomic_load(&yielded)) return 1;
    loading = 0;
    if (error)
    {
        zip.supported = 0;
        snprintf(zip.key, sizeof(zip.key), "|%.300s", name);
        explain(error, plain, sizeof(plain));
        snprintf(zip.note, sizeof(zip.note), "%s", plain);
    }
    session.host.zip(&zip);
    return 0;
}

/* The service is only useful with a WoW selected. 0, or the page knows why not. */
static int select_channel(unsigned wanted)
{
    char arguments[2 * sizeof(channels[0].path) + 32], plain[FOREVER_MENU_STATUS_BYTES] = {0};
    int error;
    channel = wanted < channel_count ? wanted : 0;
    if (!channel_count)
    {
        snprintf(plain, sizeof(plain), "No installed WoW was found.");
        error = -ENOENT;
    }
    else if (!(error = addonforge_arguments(arguments, sizeof(arguments), "path",
                                            channels[channel].path, NULL, NULL)))
        error = ask("set_install_path", arguments, 15000, NULL, plain, sizeof(plain));
    if (!error)
    {
        channel_ready = 1;
        return 0;
    }
    explain(error, plain, sizeof(plain));
    snprintf(channel_failure, sizeof(channel_failure), "%s", plain);
    session.host.log("forever addons channel=%u result=%d detail=%.160s", channel, error, plain);
    publish_failure(FOREVER_ADDON_INSTALLED, plain);
    publish_failure(FOREVER_ADDON_FIND, plain);
    return error;
}

/* The service's answer with what is installed, for the next start of the launcher. */
static void save_installed(void)
{
    char partial[512];
    FILE *file = NULL;
    int bad, fd;
    if (!session.host.saved) return;
    snprintf(partial, sizeof(partial), "%s.new", session.host.saved);
    unlink(partial);
    if ((fd = open(partial, O_WRONLY | O_CREAT | O_EXCL, 0666)) < 0) return;
    if (!(file = fdopen(fd, "wb")))
    {
        close(fd);
        unlink(partial);
        return;
    }
    bad = fprintf(file, "%s\n%s", channels[channel].path, response) < 0;
    bad |= fclose(file) != 0;
    if (bad || rename(partial, session.host.saved)) unlink(partial);
}

/* The page still waits for the service: nothing can be done to these rows yet. */
static void show_saved(unsigned wanted)
{
    static int shown;
    char plain[FOREVER_MENU_STATUS_BYTES];
    char *list;
    size_t size;
    FILE *file;
    /* Later openings still have their lists. */
    if (shown || !session.host.saved || !channel_count) return;
    shown = 1;
    channel = wanted < channel_count ? wanted : 0;
    if (!(file = fopen(session.host.saved, "rb"))) return;
    size = fread(response, 1, sizeof(response) - 1, file);
    fclose(file);
    response[size] = 0;
    if (!(list = strchr(response, '\n'))) return;
    *list++ = 0;
    if (strcmp(response, channels[channel].path) ||
        addonforge_parse_snapshot(FOREVER_ADDON_INSTALLED, list, &snapshot, plain, sizeof(plain)) ||
        !snapshot.count || !current()) return;
    snapshot.saved = 1;
    publish_as(NULL, 0);
    session.host.log("forever addons saved rows=%zu", snapshot.count);
}

static int stop_services(void)
{
    int error = session.host.stop(worker_token);
    atomic_store(&yielded, 0); /* that was about this core */
    session.host.log("forever addons stop result=%d", error);
    channel_ready = 0;
    /* It may still run and write files: stopping it is tried again. */
    if ((broken = error != 0)) return error;
    memset(core_token, 0, sizeof(core_token));
    memset(worker_token, 0, sizeof(worker_token));
    running = 0;
    return error;
}

static int start_once(void)
{
    long long started = now_ms(), ready;
    int error = 0;
    if (running)
    {
        /* Reopened before it was stopped. It may have ended by itself. */
        client.timeout_ms = 2000;
        if (!broken && !atomic_load(&yielded) && !addonforge_http_health(&client)) return 0;
        if ((error = stop_services())) return error;
    }
    atomic_store(&yielded, 0);
    if ((error = session.host.secret(core_token)) || (error = session.host.secret(worker_token)))
        return error;
    client = (struct addonforge_client){
        .port = session.host.port ? session.host.port : ADDONFORGE_CORE_PORT, .token = core_token};
    error = session.host.start(core_token, worker_token);
    running = 1; /* also after an error: one of them may run */
    ready = now_ms(); /* `start` may have waited for a long time */
    while (!error)
    {
        client.timeout_ms = 1000;
        if (!(error = addonforge_http_health(&client))) break;
        if (!wanted_still()) error = -ECANCELED;
        else if (atomic_load(&yielded)) break;
        else if (now_ms() - ready < READY_TIMEOUT_MS)
        {
            error = 0;
            usleep(50000);
        }
    }
    if (atomic_load(&yielded)) error = -EAGAIN;
    session.host.log("forever addons start result=%d ms=%lld", error, now_ms() - started);
    if (error) stop_services();
    return error;
}

/* While Battle.net starts, its processes come and go: the core is refused a
 * place, or has to give it up again. That passes. */
static int start_services(void)
{
    const unsigned patience_ms = session.host.patience_ms ? session.host.patience_ms : 30000;
    long long failed = 0;
    for (;;)
    {
        long long started = now_ms();
        int error, passes;
        error = start_once();
        if (!error) return 0;
        if (broken) return error;
        if (!wanted_still()) return -ECANCELED;
        passes = error == -EAGAIN ||
            (now_ms() - started < SHORT_ATTEMPT_MS && error != -ECANCELED && error != -ENOTSUP &&
             error != -ADDONFORGE_ERROR_STARTING && error != -ADDONFORGE_ERROR_ELFLDR);
        if (!failed)
        {
            failed = now_ms();
            if (passes) session.host.progress("Waiting for Battle.net to finish starting...", seen);
        }
        if (!passes || now_ms() - failed >= patience_ms) return error;
        for (unsigned i = 0; i < 20 && wanted_still(); i++) usleep(patience_ms * 1000 / 15 / 20);
    }
}

/* What may still run cannot be used: it is stopped, as after a closed page, and
 * the page has to be opened again. It keeps its epoch, and so its messages. */
static void close_broken(void)
{
    pthread_mutex_lock(&session.lock);
    if (current())
    {
        session.open = 0;
        session.load = 0;
    }
    pthread_mutex_unlock(&session.lock);
}

static unsigned open_channel(const struct request *request)
{
    char plain[FOREVER_MENU_STATUS_BYTES] = {0};
    int error = 0;
    channel_ready = 0;
    if (request->command == FOREVER_MENU_COMMAND_ADDONS_OPEN)
    {
        wago_status = FOREVER_WAGO_NOT_SET;
        channel_count = 0;
        error = session.host.channels(channels, &channel_count);
        if (!error)
        {
            show_saved(request->channel);
            error = start_services();
        }
    }
    if (error == -ECANCELED) return 0;
    if (error)
    {
        explain(error, plain, sizeof(plain));
        snprintf(channel_failure, sizeof(channel_failure), "%s", plain);
        publish_failure(FOREVER_ADDON_INSTALLED, plain);
        publish_failure(FOREVER_ADDON_FIND, plain);
        publish_failure(FOREVER_ADDON_ZIPS, plain);
        if (broken) close_broken();
        return 0;
    }
    return select_channel(request->channel) ? LOAD_ZIPS : LOAD_ALL;
}

/* After the core had to go: all of it again, in the same page. */
static unsigned resume(void)
{
    struct request again = {.command = FOREVER_MENU_COMMAND_ADDONS_OPEN, .channel = channel};
    session.host.log("forever addons yielded, starting again");
    stop_services();
    return open_channel(&again);
}

/* One list. Returns what is to be loaded because of it. */
static unsigned load(unsigned step)
{
    static const struct
    {
        unsigned step;
        enum forever_addon_tab tab;
        const char *command, *arguments;
        unsigned timeout_ms;
    } lists[] = {
        {LOAD_ZIPS_NOW, FOREVER_ADDON_ZIPS, "list_archives", "{}", 30000},
        {LOAD_INSTALLED, FOREVER_ADDON_INSTALLED, "scan", "{}", 60000},
        {LOAD_CATALOG, FOREVER_ADDON_FIND, "catalog_list", "{}", 60000},
        {LOAD_ZIPS, FOREVER_ADDON_ZIPS, "list_archives", "{}", 30000},
        {LOAD_UPDATES, FOREVER_ADDON_INSTALLED, "check_updates", "{}", 180000},
        {LOAD_NEWER_CATALOG, FOREVER_ADDON_FIND, "catalog_refresh", "{\"force\":false}", 120000},
    };
    char plain[FOREVER_MENU_STATUS_BYTES] = {0};
    long long started = now_ms();
    unsigned i = 0, again = 0;
    int error;
    while (lists[i].step != step) i++;
    if (step == LOAD_INSTALLED && wago_status != FOREVER_WAGO_REJECTED)
    {
        client.timeout_ms = 15000;
        addonforge_wago_key_status(&client, &wago_status);
    }
    error = ask(lists[i].command, lists[i].arguments, lists[i].timeout_ms, &interrupt_read,
                plain, sizeof(plain));
    /* Something else came first: this list is loaded after it. */
    if (error == -ECANCELED || (error && atomic_load(&yielded)))
    {
        if (step == LOAD_NEWER_CATALOG) refresh_cut = 1;
        return step;
    }
    if (step == LOAD_NEWER_CATALOG)
    {
        /* What is shown stays right without it. */
        if (!error && (refresh_cut || addonforge_result_true(response, "changed")))
            again = LOAD_CATALOG | LOAD_UPDATES;
        if (!error) refresh_cut = 0;
    }
    else
    {
        if (!error)
            error = addonforge_parse_snapshot(lists[i].tab, response, &snapshot, plain, sizeof(plain));
        if (error && current())
        {
            explain(error, plain, sizeof(plain));
            publish_failure(lists[i].tab, plain);
        }
        else if (current())
        {
            publish(NULL);
            if (lists[i].tab == FOREVER_ADDON_INSTALLED) save_installed();
        }
    }
    session.host.log("forever addons load=%s result=%d rows=%zu ms=%lld", lists[i].command, error,
                     step == LOAD_NEWER_CATALOG ? 0 : snapshot.count, now_ms() - started);
    return again;
}

/* Until there is something to do, or a failed stop is due again. */
static void wait_for_work(unsigned *retry_seconds)
{
    struct timespec until;
    if (session.open || !broken) *retry_seconds = 5;
    while (!session.change.command &&
           (session.open ? !session.request.command && !session.load && !atomic_load(&yielded) : !running || broken))
    {
        if (session.open || !broken)
        {
            pthread_cond_wait(&session.wake, &session.lock);
            continue;
        }
        until = (struct timespec){.tv_sec = now_ms() / 1000 + *retry_seconds};
        if (pthread_cond_timedwait(&session.wake, &session.lock, &until) != ETIMEDOUT) continue;
        *retry_seconds = *retry_seconds < 60 ? *retry_seconds * 2 : 60;
        return;
    }
}

static void *session_worker(void *unused)
{
    struct request request;
    unsigned retry_seconds = 5;
    (void)unused;
    for (;;)
    {
        unsigned step = 0, more = 0;
        pthread_mutex_lock(&session.lock);
        session.changing = session.mutating = 0;
        wait_for_work(&retry_seconds);
        /* Before anything else, which needs the service. */
        if (session.open && atomic_load(&yielded))
        {
            atomic_store(&interrupt_read, 0);
            if (!current()) result[0] = 0; /* else the page still has to hear of its change */
            seen = atomic_load(&epoch);
            session.changing = 1; /* a refresh would cut it off */
            session.load = 0;
            pthread_mutex_unlock(&session.lock);
            more = resume();
            pthread_mutex_lock(&session.lock);
            if (session.open && current()) session.load |= more;
            pthread_mutex_unlock(&session.lock);
            continue;
        }
        /* A change comes first: it was accepted for the WoW selected now. */
        if (session.change.command)
        {
            request = session.change;
            session.mutating = 1;
            memset(&session.change, 0, sizeof(session.change));
        }
        else
        {
            request = session.request;
            memset(&session.request, 0, sizeof(session.request));
        }
        atomic_store(&interrupt_read, 0);
        /* A change of a page that was closed does not answer the next one. */
        seen = request.command ? request.epoch : atomic_load(&epoch);
        if (!session.open && !request.command)
        {
            pthread_mutex_unlock(&session.lock);
            stop_services();
            continue;
        }
        if (!request.command)
        {
            step = session.load & -session.load;
            session.load &= ~step;
        }
        else
        {
            session.changing = 1;
            /* The lists are read again after it, but nothing else asks for the newer catalogue. */
            if (request.command == FOREVER_MENU_COMMAND_ADDONS_OPEN ||
                request.command == FOREVER_MENU_COMMAND_ADDONS_REFRESH)
                session.load = 0;
            else if (request.command != FOREVER_MENU_COMMAND_ADDONS_INSPECT_ZIP)
                session.load &= LOAD_NEWER_CATALOG;
        }
        pthread_mutex_unlock(&session.lock);

        if (step) more = load(step);
        else if (request.command == FOREVER_MENU_COMMAND_ADDONS_INSPECT_ZIP)
        {
            loading = 1;
            if (inspect_zip(request.key))
            {
                pthread_mutex_lock(&session.lock);
                if (session.open && current() && !session.request.command) session.request = request;
                pthread_mutex_unlock(&session.lock);
            }
        }
        else
        {
            loading = 1;
            if (request.command == FOREVER_MENU_COMMAND_ADDONS_OPEN ||
                request.command == FOREVER_MENU_COMMAND_ADDONS_REFRESH)
            {
                result[0] = 0;
                more = open_channel(&request);
            }
            else
            {
                change(&request);
                /* The ZIP list first where the user is looking at it. */
                if (channel_ready)
                    more = request.command == FOREVER_MENU_COMMAND_ADDONS_DELETE_ZIP ||
                           request.command == FOREVER_MENU_COMMAND_ADDONS_INSTALL_ZIP ?
                            (LOAD_AFTER_CHANGE & ~LOAD_ZIPS) | LOAD_ZIPS_NOW : LOAD_AFTER_CHANGE;
                else publish_failure(FOREVER_ADDON_INSTALLED, channel_failure);
            }
        }
        memset(&request, 0, sizeof(request));
        pthread_mutex_lock(&session.lock);
        /* Lists of a page that was closed or changed meanwhile are not wanted. */
        if (session.open && current()) session.load |= more;
        pthread_mutex_unlock(&session.lock);
    }
    return NULL;
}

int addonforge_session_init(const struct addonforge_session_host *host)
{
    pthread_mutex_lock(&session.lock);
    session.host = *host;
    session.ready = 1;
    pthread_mutex_unlock(&session.lock);
    return 0;
}

static void close_session(void)
{
    session.open = 0;
    session.load = 0;
    memset(&session.request, 0, sizeof(session.request));
    atomic_fetch_add(&epoch, 1);
    atomic_store(&interrupt_read, 1);
}

int addonforge_session_yield(unsigned *closed)
{
    int again;
    pthread_mutex_lock(&session.lock);
    if ((again = session.open && !session.mutating && !session.change.command))
    {
        atomic_store(&yielded, 1);
        atomic_store(&interrupt_read, 1);
    }
    else close_session();
    *closed = atomic_load(&epoch);
    pthread_cond_signal(&session.wake);
    pthread_mutex_unlock(&session.lock);
    return again;
}

int addonforge_session_action(enum forever_menu_command command, unsigned wanted, const char *key)
{
    int error = 0;
    pthread_mutex_lock(&session.lock);
    if (command == FOREVER_MENU_COMMAND_ADDONS_CLOSE)
    {
        close_session();
        goto done;
    }
    if (!session.ready) error = -ENOTSUP;
    else if (wanted >= FOREVER_ADDON_CHANNELS) error = -EINVAL;
    else if (key && strlen(key) >= sizeof(session.request.key)) error = -EFBIG;
    else if (command != FOREVER_MENU_COMMAND_ADDONS_OPEN && !session.open) error = -ESRCH;
    if (error) goto done;
    if (command == FOREVER_MENU_COMMAND_ADDONS_LIST_ZIPS)
    {
        session.load |= LOAD_ZIPS_NOW;
        if (!session.changing) atomic_store(&interrupt_read, 1);
        goto done;
    }
    if (command != FOREVER_MENU_COMMAND_ADDONS_OPEN &&
        (session.request.command || session.change.command || session.changing || atomic_load(&yielded)))
    {
        error = -EBUSY;
        goto done;
    }
    if (!session.started)
    {
        pthread_t thread;
        if ((error = -pthread_create(&thread, NULL, session_worker, NULL))) goto done;
        pthread_detach(thread);
        session.started = 1;
    }
    if (command == FOREVER_MENU_COMMAND_ADDONS_OPEN || command == FOREVER_MENU_COMMAND_ADDONS_REFRESH)
    {
        session.open = 1;
        atomic_fetch_add(&epoch, 1);
    }
    {
        int reads = command == FOREVER_MENU_COMMAND_ADDONS_OPEN ||
            command == FOREVER_MENU_COMMAND_ADDONS_REFRESH ||
            command == FOREVER_MENU_COMMAND_ADDONS_INSPECT_ZIP;
        struct request *slot = reads ? &session.request : &session.change;
        slot->command = command;
        slot->channel = wanted;
        slot->epoch = atomic_load(&epoch);
        snprintf(slot->key, sizeof(slot->key), "%s", key ? key : "");
    }
    atomic_store(&interrupt_read, 1);
done:
    pthread_cond_signal(&session.wake);
    pthread_mutex_unlock(&session.lock);
    return error;
}

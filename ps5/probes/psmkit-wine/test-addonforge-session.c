/* The real session thread, client and menu against a service that this test plays. */
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "../../title/addonforge-session.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct forever_menu_state menu;
static char requests[8192], progress[256], held[64];
static int starts, stops, start_error, stop_error, dead, fail_change, channel_error, unchanged;
static atomic_int hold, port_ready;
static unsigned short port;

static void note(const char *text)
{
    size_t used = strlen(requests);
    snprintf(requests + used, sizeof(requests) - used, "%s;", text);
}

static const char *answer(const char *command, const char *request)
{
    static int catalogue;
    if (!strcmp(command, "wago_key_status")) return "{\"set\":false,\"valid\":null}";
    if (!strcmp(command, "operation_progress")) return "{\"message\":\"Downloading addon... 37%\"}";
    if (!strcmp(command, "set_install_path")) return channel_error ? NULL : "{}";
    if (!strcmp(command, "scan"))
        return "[{\"key\":\"cat:a\",\"name\":\"Alpha\",\"status\":\"checking\"}]";
    if (!strcmp(command, "check_updates"))
        return "[{\"key\":\"cat:a\",\"name\":\"Alpha\",\"status\":\"update\"}]";
    if (!strcmp(command, "catalog_list"))
        return catalogue++ ? "{\"notice\":\"\",\"rows\":[{\"key\":\"cat:b\",\"name\":\"Beta\",\"github\":\"o/b\"},"
            "{\"key\":\"cat:c\",\"name\":\"Gamma\",\"github\":\"o/c\"}]}" :
            "{\"notice\":\"\",\"rows\":[{\"key\":\"cat:b\",\"name\":\"Beta\",\"github\":\"o/b\"}]}";
    if (!strcmp(command, "list_archives")) return "[{\"name\":\"x y.zip\",\"size\":1500000,\"modified\":1}]";
    if (!strcmp(command, "catalog_refresh")) return unchanged ? "{\"changed\":false}" : "{\"changed\":true}";
    if (!strcmp(command, "inspect_archive"))
    {
        assert(strstr(request, "{\"name\":\"x y.zip\"}"));
        return "{\"name\":\"x y.zip\",\"title\":\"Xylo\",\"version\":\"3\",\"supported\":true,"
               "\"note\":\"New addon.\",\"fingerprint\":\"f1\"}";
    }
    if (!strcmp(command, "delete_archive"))
    {
        assert(strstr(request, "{\"name\":\"x y.zip\",\"removal\":\"9f\"}"));
        return "{\"message\":\"Deleted x y.zip.\"}";
    }
    if (!strcmp(command, "install_archive"))
        assert(strstr(request, "{\"name\":\"x y.zip\",\"fingerprint\":\"f1\"}"));
    if (fail_change) return NULL;
    if (!strcmp(command, "install_archive")) return "{\"message\":\"Installed Xylo from x y.zip.\"}";
    return "{\"key\":\"cat:b\",\"name\":\"Beta\"}";
}

static void *serve_one(void *argument)
{
    int fd = (int)(long)argument;
    char request[4096] = {0}, response[4096], body[3000], command[64] = {0};
    const char *at, *result;
    size_t used = 0;
    while (!(at = strstr(request, "\r\n\r\n")) ||
           strlen(at + 4) < strtoul(strstr(request, "Content-Length: ") + 16, NULL, 10))
    {
        ssize_t count = recv(fd, request + used, sizeof(request) - 1 - used, 0);
        if (count <= 0) goto done;
        used += (size_t)count;
    }
    pthread_mutex_lock(&lock);
    int silent = dead;
    pthread_mutex_unlock(&lock);
    if (silent) goto done;
    if (strstr(request, "GET /health")) snprintf(body, sizeof(body), "{\"ok\":true,\"result\":{\"status\":\"ready\"}}");
    else
    {
        sscanf(strstr(request, "\"command\":\"") + 11, "%63[a-z_]", command);
        pthread_mutex_lock(&lock);
        if (strcmp(command, "operation_progress") && strcmp(command, "wago_key_status")) note(command);
        result = answer(command, request);
        pthread_mutex_unlock(&lock);
        for (int waits = 1; waits;)
        {
            pthread_mutex_lock(&lock);
            waits = atomic_load(&hold) && !strcmp(command, held);
            pthread_mutex_unlock(&lock);
            if (waits) usleep(1000);
        }
        if (result) snprintf(body, sizeof(body), "{\"ok\":true,\"result\":%s}", result);
        else snprintf(body, sizeof(body), "{\"ok\":false,\"error\":\"The fixture says no.\"}");
    }
    snprintf(response, sizeof(response), "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
    send(fd, response, strlen(response), 0);
done:
    close(fd);
    return NULL;
}

static void *serve(void *unused)
{
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t size = sizeof(address);
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    (void)unused;
    assert(!bind(listener, (struct sockaddr *)&address, sizeof(address)) && !listen(listener, 16));
    assert(!getsockname(listener, (struct sockaddr *)&address, &size));
    port = ntohs(address.sin_port);
    atomic_store(&port_ready, 1);
    for (;;)
    {
        pthread_t thread;
        int fd = accept(listener, NULL, NULL), on = 1;
        assert(fd >= 0);
#ifdef SO_NOSIGPIPE
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#else
        (void)on;
#endif
        assert(!pthread_create(&thread, NULL, serve_one, (void *)(long)fd));
        pthread_detach(thread);
    }
}

#define LOCKED(statement) do { pthread_mutex_lock(&lock); statement; pthread_mutex_unlock(&lock); } while (0)
static int no_channels;
static int host_channels(struct forever_addon_install *channels, size_t *count)
{
    int missing;
    LOCKED(missing = no_channels);
    if (missing) return -EIO;
    *count = 2;
    snprintf(channels[0].path, sizeof(channels[0].path), "C:\\WoW\\_retail_");
    snprintf(channels[0].label, sizeof(channels[0].label), "Retail");
    snprintf(channels[1].path, sizeof(channels[1].path), "C:\\WoW\\_classic_");
    snprintf(channels[1].label, sizeof(channels[1].label), "Classic");
    return 0;
}
static int host_secret(char token[65]) { memset(token, 'a', 64); token[64] = 0; return 0; }
static int refusals; /* starts without a place for the core */
static int absent, retry_result; /* attempts until what `start` needs is there */
static atomic_int attempts;
static int attempt(void *unused)
{
    int missing;
    (void)unused;
    atomic_fetch_add(&attempts, 1);
    pthread_mutex_lock(&lock);
    missing = absent && absent-- > 0;
    pthread_mutex_unlock(&lock);
    return missing ? ADDONFORGE_ERROR_STARTING : 0;
}
static int host_start(const char *core, const char *worker)
{
    int error;
    if ((error = addonforge_session_retry(attempt, NULL, 3000, "Waiting for the fixture...")))
    {
        pthread_mutex_lock(&lock);
        starts++;
        retry_result = error;
        pthread_mutex_unlock(&lock);
        return error;
    }
    assert(strlen(core) == 64 && strlen(worker) == 64);
    pthread_mutex_lock(&lock);
    starts++;
    error = refusals && refusals-- > 0 ? -EIO : start_error;
    pthread_mutex_unlock(&lock);
    return error;
}
static int host_stop(const char *worker)
{
    int error;
    assert(strlen(worker) == 64);
    pthread_mutex_lock(&lock);
    error = stop_error;
    stops++;
    if (!stop_error) dead = 0;
    pthread_mutex_unlock(&lock);
    return error;
}
static void host_log(const char *format, ...)
{
    char line[512];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    assert(!strstr(line, "aaaaaaaa") && !strstr(line, "my-secret-key"));
}
static int host_snapshot(const struct forever_addon_snapshot *snapshot)
{
    if (snapshot->epoch != addonforge_session_epoch()) return -1;
    pthread_mutex_lock(&lock);
    forever_menu_addon_snapshot(&menu, snapshot);
    pthread_mutex_unlock(&lock);
    return 0;
}
static void host_zip(const struct forever_addon_zip *zip)
{
    pthread_mutex_lock(&lock);
    if (zip->epoch == addonforge_session_epoch()) forever_menu_addon_zip(&menu, zip);
    pthread_mutex_unlock(&lock);
}
static void host_progress(const char *text, unsigned epoch)
{
    pthread_mutex_lock(&lock);
    if (epoch == addonforge_session_epoch()) snprintf(progress, sizeof(progress), "%s", text);
    pthread_mutex_unlock(&lock);
}

static int apply(struct forever_menu_result result)
{
    if (result.command == FOREVER_MENU_COMMAND_NONE) return 0;
    return addonforge_session_action(result.command, (unsigned)result.channel,
                                     result.key[0] ? result.key : NULL);
}

#define UNTIL(condition) do { int met = 0, tries = 0; \
    while (!met) { LOCKED(met = !!(condition)); if (!met) { usleep(2000); \
        if (++tries > 5000) { LOCKED(printf("%s:%d %s | %s | %s\n", __FILE__, __LINE__, #condition, requests, menu.status)); assert(0); } } } \
    } while (0)

static void open_page(void)
{
    struct forever_menu_result result;
    LOCKED(
        requests[0] = 0;
        forever_menu_open(&menu, &(struct forever_menu_values){0});
        result = forever_menu_click_line(&menu, FOREVER_MENU_LINE_ADDONS, -1));
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_OPEN && !apply(result));
}

static void close_page(void)
{
    LOCKED(forever_menu_close(&menu));
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_CLOSE, 0, NULL));
}

/* The page waits for its first list, which does not come. */
static void cut_refresh(void)
{
    LOCKED(snprintf(held, sizeof(held), "scan"); requests[0] = 0; menu.addon_loading = 1);
    atomic_store(&hold, 1);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_REFRESH, 0, NULL));
    UNTIL(strstr(requests, "scan"));
}

static char saved[] = "/tmp/forever-addons-saved-XXXXXX";

static void write_saved(const char *text)
{
    FILE *file = fopen(saved, "wb");
    assert(file && fputs(text, file) >= 0 && !fclose(file));
}

static int saved_has(const char *text)
{
    char content[4096];
    FILE *file = fopen(saved, "rb");
    assert(file);
    content[fread(content, 1, sizeof(content) - 1, file)] = 0;
    fclose(file);
    return strstr(content, text) != NULL;
}

static struct forever_menu_result button(enum forever_addon_button which)
{
    struct forever_menu_result result;
    LOCKED(result = forever_menu_addon_button(&menu, which));
    return result;
}

static struct forever_menu_result cross(void)
{
    struct forever_menu_result result;
    LOCKED(result = forever_menu_select(&menu));
    return result;
}

#define ALL_LOADED "set_install_path;scan;catalog_list;list_archives;check_updates;" \
    "catalog_refresh;catalog_list;check_updates;"
#define RELOADED "scan;catalog_list;list_archives;check_updates;"

int main(void)
{
    struct addonforge_session_host host = {
        .channels = host_channels, .secret = host_secret, .start = host_start, .stop = host_stop,
        .log = host_log, .snapshot = host_snapshot, .zip = host_zip, .progress = host_progress};
    pthread_t thread;
    unsigned closed, tried;
    struct forever_menu_result result;
    assert(!pthread_create(&thread, NULL, serve, NULL));
    while (!atomic_load(&port_ready)) usleep(1000);
    host.port = port;
    assert(!close(mkstemp(saved)));
    host.saved = saved;
    host.patience_ms = 300;
    forever_menu_init(&menu);
    assert(addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_OPEN, 0, NULL) == -ENOTSUP);
    assert(!addonforge_session_init(&host));
    assert(addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_UPDATE_ALL, 0, NULL) == -ESRCH);

    /* Opening shows what is installed before the updates are known, then the rest.
     * Until the service answers it is the list of the last run, to look at only. */
    LOCKED(snprintf(held, sizeof(held), "set_install_path"));
    atomic_store(&hold, 1);
    write_saved("C:\\WoW\\_retail_\n{\"ok\":true,\"result\":[{\"key\":\"cat:old\",\"name\":\"Old\",\"status\":\"ok\"}]}");
    open_page();
    UNTIL(menu.addon_count == 1);
    LOCKED(assert(menu.addon_loading && !strcmp(menu.addon_installed_rows[0].key, "cat:old")));
    assert(button(FOREVER_ADDON_R3).command == FOREVER_MENU_COMMAND_NONE);
    LOCKED(assert(menu.page == FOREVER_MENU_ADDON_PAGE); snprintf(held, sizeof(held), "check_updates"));
    UNTIL(strstr(requests, "check_updates"));
    LOCKED(
        assert(!menu.addon_loading && menu.addon_count == 1);
        assert(menu.addon_installed_rows[0].checking);
        assert(menu.addon_lists[FOREVER_ADDON_FIND].count == 1));
    /* A tab change asks for nothing, and the ZIP tab looks again at once. */
    assert(!apply(button(FOREVER_ADDON_RIGHT)));
    result = button(FOREVER_ADDON_RIGHT);
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_LIST_ZIPS && !apply(result));
    UNTIL(strstr(requests, "check_updates;list_archives;check_updates;"));
    atomic_store(&hold, 0);
    UNTIL(strstr(requests, "catalog_refresh;catalog_list;check_updates;"));
    UNTIL(menu.addon_installed_rows[0].update_available);
    UNTIL(saved_has("\"status\":\"update\""));
    assert(saved_has("C:\\WoW\\_retail_\n") && !saved_has("cat:old"));
    UNTIL(menu.addon_lists[FOREVER_ADDON_FIND].count == 2); /* the newer catalogue */

    /* ZIP: details first, then exactly that file; the tab stays usable. */
    result = cross();
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_INSPECT_ZIP && !apply(result));
    UNTIL(menu.page == FOREVER_MENU_ADDON_CONFIRM);
    LOCKED(assert(!menu.confirmation_selected && !strcmp(menu.addon_confirm.name, "Xylo")));
    LOCKED(forever_menu_move(&menu, 1); requests[0] = 0);
    LOCKED(snprintf(held, sizeof(held), "install_archive"));
    atomic_store(&hold, 1);
    result = cross();
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_INSTALL_ZIP && !apply(result));
    UNTIL(!strcmp(progress, "Downloading addon... 37%"));
    /* Nothing interrupts a change, and a second one is refused. */
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_LIST_ZIPS, 0, NULL));
    assert(addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_UPDATE_ALL, 0, NULL) == -EBUSY);
    LOCKED(assert(menu.addon_loading));
    atomic_store(&hold, 0);
    UNTIL(!menu.addon_loading);
    LOCKED(assert(!strcmp(menu.status, "Installed Xylo from x y.zip.")));
    /* All of it: what is still to come would be counted with the next change. */
    UNTIL(strstr(requests, "list_archives;scan;catalog_list;check_updates;"
                           "catalog_refresh;catalog_list;check_updates;"));

    /* Deleting a ZIP file names exactly the one that was shown. */
    LOCKED(requests[0] = 0; menu.addon_loading = 1);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_DELETE_ZIP, 0, "9f|x y.zip"));
    UNTIL(!menu.addon_loading);
    LOCKED(assert(!strcmp(menu.status, "Deleted x y.zip.")));
    UNTIL(!strcmp(requests, "delete_archive;list_archives;scan;catalog_list;check_updates;"
                            "catalog_refresh;catalog_list;check_updates;"));

    /* A refused change says why, and the lists are read again. */
    LOCKED(fail_change = 1; requests[0] = 0; menu.addon_loading = 1);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_INSTALL_GITHUB, 0, "o/r"));
    UNTIL(!menu.addon_loading);
    LOCKED(assert(!strcmp(menu.status, "The fixture says no.")); fail_change = 0);
    UNTIL(!strcmp(requests, "install_github;" RELOADED "catalog_refresh;catalog_list;check_updates;"));

    /* Another WoW: its lists only, and the old ones are gone at once. */
    LOCKED(requests[0] = 0);
    result = button(FOREVER_ADDON_R2);
    assert(result.command == FOREVER_MENU_COMMAND_ADDONS_REFRESH && result.channel == 1);
    LOCKED(assert(!menu.addon_lists[FOREVER_ADDON_INSTALLED].loaded));
    assert(!apply(result));
    UNTIL(!strcmp(requests, ALL_LOADED));
    LOCKED(assert(menu.addon_channel == 1 && strstr(menu.addon_lists_path, "_classic_")));

    /* Closing during a list stops at once. The lists are there on reopening. */
    LOCKED(requests[0] = 0);
    LOCKED(snprintf(held, sizeof(held), "scan"));
    atomic_store(&hold, 1);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_REFRESH, 1, NULL));
    UNTIL(strstr(requests, "scan"));
    close_page();
    UNTIL(stops == 1);
    open_page();
    LOCKED(assert(menu.addon_count == 1 && menu.addon_loading && menu.addon_channel == 1));
    atomic_store(&hold, 0);
    UNTIL(!strcmp(requests, ALL_LOADED));
    LOCKED(assert(starts == 2));

    /* Closing during a change lets it finish; reopening keeps the service. */
    LOCKED(snprintf(held, sizeof(held), "update_all"));
    atomic_store(&hold, 1);
    LOCKED(requests[0] = 0);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_UPDATE_ALL, 1, NULL));
    UNTIL(strstr(requests, "update_all"));
    close_page();
    open_page();
    usleep(100000);
    LOCKED(assert(stops == 1 && menu.addon_loading && !requests[0]));
    atomic_store(&hold, 0);
    UNTIL(!strcmp(requests, ALL_LOADED));
    LOCKED(assert(starts == 2 && stops == 1));

    /* A key never reaches a log line (host_log checks) and is confirmed. */
    LOCKED(menu.addon_loading = 1);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_WAGO_REMOVE, 1, NULL));
    UNTIL(!menu.addon_loading);

    /* A WoW the service does not know: said on every list, nothing else asked. */
    LOCKED(channel_error = 1; requests[0] = 0; menu.addon_loading = 1);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_REFRESH, 0, NULL));
    UNTIL(strstr(requests, "list_archives") && !menu.addon_loading); /* asked, and answered */
    LOCKED(
        assert(!menu.addon_loading && !strcmp(menu.status, "The fixture says no."));
        assert(!strcmp(menu.addon_lists[FOREVER_ADDON_FIND].notice, "The fixture says no."));
        channel_error = 0);
    /* The service still has the WoW from before: nothing may be changed there. */
    LOCKED(requests[0] = 0; menu.addon_loading = 1);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_INSTALL_GITHUB, 0, "o/r"));
    UNTIL(!menu.addon_loading);
    LOCKED(assert(!strcmp(menu.status, "The fixture says no.") && !strstr(requests, "install_github")));
    LOCKED(menu.addon_loading = 1; menu.addon_tab = FOREVER_ADDON_ZIPS;
           snprintf(menu.addon_zip_asked, sizeof(menu.addon_zip_asked), "x y.zip"));
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_INSPECT_ZIP, 0, "x y.zip"));
    UNTIL(!menu.addon_loading);
    LOCKED(assert(!strcmp(menu.status, "The fixture says no.") && !strstr(requests, "inspect_archive")));
    close_page();
    UNTIL(stops == 2);

    /* A service that does not start is stopped again and can be tried again. */
    LOCKED(start_error = -EIO);
    open_page();
    UNTIL(!menu.addon_loading);
    LOCKED(assert(strstr(menu.status, "Could not reach the addon service")));
    LOCKED(assert(starts > 4 && stops == starts); starts = stops = 3; start_error = 0);
    close_page();
    open_page();
    UNTIL(!strcmp(requests, ALL_LOADED));

    /* What the service needs is not there yet: waited for, and the page says so. */
    close_page();
    UNTIL(stops == 4);
    LOCKED(absent = 23; progress[0] = 0);
    open_page();
    UNTIL(!strcmp(progress, "Waiting for the fixture..."));
    LOCKED(assert(menu.addon_loading));
    UNTIL(!strcmp(requests, ALL_LOADED));
    /* Closing the page ends the wait at once. */
    close_page();
    UNTIL(stops == 5);
    LOCKED(absent = 1000000; retry_result = 0);
    atomic_store(&attempts, 0);
    open_page();
    while (atomic_load(&attempts) < 2) usleep(1000);
    close_page();
    UNTIL(retry_result == -ECANCELED && stops == 6);
    /* It never comes: said in plain words, and the next opening tries again. */
    open_page();
    UNTIL(!menu.addon_loading);
    LOCKED(assert(!strcmp(menu.status, "Battle.net is still starting. Wait a moment, then reopen Addons."));
           absent = 0);
    close_page();
    open_page();
    UNTIL(!strcmp(requests, ALL_LOADED));

    /* No place for the core while Battle.net starts: it is tried again. */
    LOCKED(stops = 0);
    close_page();
    UNTIL(stops == 1);
    LOCKED(refusals = 3; starts = stops = 0; progress[0] = 0);
    open_page();
    UNTIL(!strcmp(requests, ALL_LOADED));
    LOCKED(assert(starts == 4 && stops == 3 && !menu.addon_loading);
           assert(!strcmp(progress, "Waiting for Battle.net to finish starting...")));

    /* The core has to go during a list: the page stays and gets all of them. */
    LOCKED(snprintf(held, sizeof(held), "scan"); requests[0] = 0; menu.addon_loading = 1);
    atomic_store(&hold, 1);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_REFRESH, 0, NULL));
    UNTIL(strstr(requests, "scan"));
    LOCKED(requests[0] = 0);
    assert(addonforge_session_yield(&closed));
    atomic_store(&hold, 0);
    UNTIL(!strcmp(requests, ALL_LOADED));
    LOCKED(assert(starts == 5 && stops == 4 && !menu.addon_loading && !menu.status[0]));
    /* When all is loaded: the same, and nothing on the page waits. */
    LOCKED(requests[0] = 0);
    assert(addonforge_session_yield(&closed));
    UNTIL(!strcmp(requests, ALL_LOADED));
    LOCKED(assert(starts == 6 && stops == 5 && !menu.addon_loading));
    /* What a ZIP file has inside is asked for again. */
    LOCKED(snprintf(held, sizeof(held), "inspect_archive"); requests[0] = 0; menu.addon_loading = 1);
    atomic_store(&hold, 1);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_INSPECT_ZIP, 0, "x y.zip"));
    UNTIL(strstr(requests, "inspect_archive"));
    LOCKED(requests[0] = 0);
    assert(addonforge_session_yield(&closed));
    atomic_store(&hold, 0);
    UNTIL(strstr(requests, "set_install_path;inspect_archive;") && !menu.addon_loading);
    UNTIL(strstr(requests, "catalog_refresh;catalog_list;check_updates;"));
    /* What a change came to is still said when the core goes during the lists
     * after it, and no other change is accepted in between. */
    LOCKED(snprintf(held, sizeof(held), "scan"); requests[0] = 0; menu.addon_loading = 1; menu.status[0] = 0);
    atomic_store(&hold, 1);
    LOCKED(fail_change = 1);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_UPDATE_ALL, 0, NULL));
    UNTIL(strstr(requests, "update_all;scan;"));
    LOCKED(fail_change = 0; requests[0] = 0);
    assert(addonforge_session_yield(&closed));
    assert(addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_UPDATE_ALL, 0, NULL) == -EBUSY);
    atomic_store(&hold, 0);
    UNTIL(!strcmp(requests, ALL_LOADED));
    LOCKED(assert(!menu.addon_loading && strstr(menu.status, "The fixture says no.")));
    /* A change is never made twice: then the page has to be paused. */
    LOCKED(snprintf(held, sizeof(held), "update_all"); requests[0] = 0; menu.addon_loading = 1);
    atomic_store(&hold, 1);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_UPDATE_ALL, 0, NULL));
    UNTIL(strstr(requests, "update_all"));
    LOCKED(stops = 0);
    assert(!addonforge_session_yield(&closed) && closed == addonforge_session_epoch());
    atomic_store(&hold, 0);
    UNTIL(stops == 1);
    LOCKED(assert(!strcmp(requests, "update_all;")); forever_menu_close(&menu));

    /* It has to go and cannot be stopped: the page says so and does not wait. */
    open_page();
    UNTIL(!strcmp(requests, ALL_LOADED));
    cut_refresh();
    LOCKED(stop_error = -EIO);
    assert(addonforge_session_yield(&closed));
    atomic_store(&hold, 0);
    UNTIL(!menu.addon_loading && strstr(menu.status, "error 5"));
    LOCKED(stop_error = 0; forever_menu_close(&menu));
    /* Nor for ever when the installed WoWs cannot be read then. */
    open_page();
    UNTIL(!strcmp(requests, ALL_LOADED));
    cut_refresh();
    LOCKED(no_channels = 1; stops = 0);
    assert(addonforge_session_yield(&closed));
    atomic_store(&hold, 0);
    UNTIL(!menu.addon_loading && strstr(menu.status, "error 5"));
    usleep(100000);
    LOCKED(assert(stops == 1); no_channels = 0);
    close_page();
    /* It has to go just when the page is opened again: that is not forgotten. */
    open_page();
    UNTIL(!strcmp(requests, ALL_LOADED));
    LOCKED(starts = 0);
    close_page();
    open_page();
    assert(addonforge_session_yield(&closed));
    UNTIL(starts >= 1 && strstr(requests, ALL_LOADED) && !menu.addon_loading);
    /* A refresh does not cut off the start that the page waits for. */
    LOCKED(absent = 5; requests[0] = 0; atomic_store(&attempts, 0));
    assert(addonforge_session_yield(&closed));
    UNTIL(atomic_load(&attempts) >= 1);
    assert(addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_REFRESH, 0, NULL) == -EBUSY);
    UNTIL(!strcmp(requests, ALL_LOADED));
    /* A start for a page that was closed ends, also when another one is open. */
    LOCKED(stops = 0);
    close_page();
    UNTIL(stops == 1);
    LOCKED(absent = 25; retry_result = starts = 0; atomic_store(&attempts, 0));
    open_page();
    UNTIL(atomic_load(&attempts) >= 2);
    close_page();
    open_page();
    UNTIL(starts == 1);
    LOCKED(assert(retry_result == -ECANCELED); tried = (unsigned)absent; absent = 0);
    assert(tried > 0);
    UNTIL(!strcmp(requests, ALL_LOADED));
    LOCKED(starts = 4; stops = 3); /* as before these cases */

    /* A ZIP list does not end the wait for the installed list. */
    LOCKED(snprintf(held, sizeof(held), "scan"));
    atomic_store(&hold, 1);
    LOCKED(requests[0] = 0; menu.addon_loading = 1);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_REFRESH, 0, NULL));
    UNTIL(strstr(requests, "scan"));
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_LIST_ZIPS, 0, NULL));
    UNTIL(strstr(requests, "list_archives;scan;"));
    LOCKED(assert(menu.addon_loading));
    atomic_store(&hold, 0);
    UNTIL(!menu.addon_loading && strstr(requests, "catalog_refresh;catalog_list;check_updates;"));

    /* An interrupted catalogue refresh is followed by a new list in any case. */
    LOCKED(snprintf(held, sizeof(held), "catalog_refresh"));
    atomic_store(&hold, 1);
    LOCKED(requests[0] = 0);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_REFRESH, 0, NULL));
    UNTIL(strstr(requests, "catalog_refresh"));
    LOCKED(unchanged = 1);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_LIST_ZIPS, 0, NULL));
    atomic_store(&hold, 0);
    UNTIL(strstr(requests, "list_archives;catalog_refresh;catalog_list;check_updates;"));
    LOCKED(unchanged = 0);

    /* A change accepted during a list is made although the page closes. */
    LOCKED(snprintf(held, sizeof(held), "check_updates"));
    atomic_store(&hold, 1);
    LOCKED(requests[0] = 0);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_REFRESH, 0, NULL));
    UNTIL(strstr(requests, "check_updates"));
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_REMOVE, 0, "12ab|cat:a"));
    close_page();
    atomic_store(&hold, 0);
    UNTIL(stops == 4);
    LOCKED(assert(strstr(requests, "remove_package")));

    /* A service that ended by itself is replaced on reopening. */
    open_page();
    UNTIL(!strcmp(requests, ALL_LOADED));
    LOCKED(assert(starts == 5); dead = 1);
    close_page();
    open_page();
    UNTIL(!strcmp(requests, ALL_LOADED));
    LOCKED(assert(starts == 6 && stops == 5));

    /* A stop that failed is tried again without anyone asking. */
    LOCKED(stop_error = -EIO);
    close_page();
    UNTIL(stops == 6);
    LOCKED(stop_error = 0);
    UNTIL(stops == 7);
    usleep(50000);
    LOCKED(assert(stops == 7));

    /* A service that neither starts nor stops is not used by the open page,
     * and is stopped without anyone closing it. */
    LOCKED(start_error = stop_error = -EIO);
    open_page();
    UNTIL(!menu.addon_loading && menu.addon_lists[FOREVER_ADDON_ZIPS].loaded);
    LOCKED(assert(stops == 8 && strstr(menu.status, "Could not reach the addon service")));
    UNTIL(addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_REFRESH, 0, NULL) == -ESRCH);
    LOCKED(assert(!requests[0]); start_error = stop_error = 0);
    UNTIL(stops == 9);
    close_page();

    /* A change waits for a list, and the page is closed and opened meanwhile:
     * its answer does not end the wait of the new page. */
    LOCKED(channel_error = 1);
    LOCKED(snprintf(held, sizeof(held), "list_archives"));
    atomic_store(&hold, 1);
    open_page();
    UNTIL(strstr(requests, "list_archives"));
    LOCKED(channel_error = 0);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_INSTALL_GITHUB, 0, "o/r"));
    close_page();
    LOCKED(snprintf(held, sizeof(held), "scan"));
    open_page();
    UNTIL(strstr(requests, "scan"));
    LOCKED(assert(menu.addon_loading && !strstr(requests, "install_github")));
    atomic_store(&hold, 0);
    UNTIL(!menu.addon_loading);
    LOCKED(assert(menu.addon_count == 1));
    UNTIL(strstr(requests, "catalog_refresh;catalog_list;check_updates;"));

    /* A change before the newer catalogue was asked for does not lose it. */
    LOCKED(snprintf(held, sizeof(held), "check_updates"));
    atomic_store(&hold, 1);
    LOCKED(requests[0] = 0);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_REFRESH, 0, NULL));
    UNTIL(strstr(requests, "check_updates"));
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_REMOVE, 0, "12ab|cat:a"));
    atomic_store(&hold, 0);
    UNTIL(strstr(requests, "remove_package;" RELOADED "catalog_refresh;catalog_list;check_updates;"));

    /* But another WoW that cannot be selected does drop it: it was for the one before. */
    LOCKED(snprintf(held, sizeof(held), "check_updates"));
    atomic_store(&hold, 1);
    LOCKED(requests[0] = 0);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_REFRESH, 0, NULL));
    UNTIL(strstr(requests, "check_updates"));
    LOCKED(channel_error = 1; requests[0] = 0);
    assert(!addonforge_session_action(FOREVER_MENU_COMMAND_ADDONS_REFRESH, 1, NULL));
    atomic_store(&hold, 0);
    UNTIL(strstr(requests, "list_archives"));
    usleep(100000);
    LOCKED(assert(!strcmp(requests, "set_install_path;list_archives;")));
    unlink(saved);
    puts("addonforge session: PASS (loading order, interruption, changes, channels, reopening)");
    return 0;
}

/* Exercise the production admission gate with deterministic child EOF/clock boundaries. */
#define _DEFAULT_SOURCE
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include "protocol.h"
#include "../../title/forever-menu.h"
#include "../../addonforge/wow-autostart.h"

#define PW_RUNTIME_HEADLESS 0
#define PW_RUNTIME_GPU 0
struct wine_ps5_title_spawn { char *const *argv; unsigned windows_pid; };
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct pw_slot slots[PW_CHILDREN];
static uint64_t generation = 7, addonforge_nonce, autostart_nonce;
static int stopping, stop_calls, kill_calls, reap_after_kill, stop_during_wait;
static int64_t clock_ms, graceful_eof, forced_eof;
static int addon_open;
static pthread_mutex_t message_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct forever_addon_snapshot pending_addon_snapshot;
static int pending_addon_list;
static enum { ADDON_TEXT_NONE, ADDON_TEXT_PROGRESS, ADDON_TEXT_ERROR, ADDON_TEXT_PAUSE } pending_addon_text;
static unsigned pending_addon_text_epoch, session_epoch = 1;
static char pending_addon_error[FOREVER_MENU_STATUS_BYTES];
#define addon_notice pending_addon_error
static int64_t admission_now_ms(void) { return clock_ms; }
/* The transport object retains its real clock; only the extracted gate uses this one. */
#define io_now_ms admission_now_ms
static void admission_log(const char *format, ...) { (void)format; }
#define io_log admission_log
int sceKernelDebugOutText(int channel, const char *text)
{
    (void)channel;
    (void)text;
    return 0;
}

static unsigned forever_title_addons_epoch(void) { return session_epoch; }
static int restarts, yield_calls; /* the page starts the service again by itself */
static int addonforge_session_yield(unsigned *closed)
{
    /* Stopping the Windows helper must not run while the supervisor lock is held. */
    assert(!pthread_mutex_trylock(&lock));
    pthread_mutex_unlock(&lock);
    yield_calls += restarts;
    if (restarts) return 1;
    addon_open = 0;
    stop_calls++;
    *closed = ++session_epoch;
    return 0;
}
static int kill_slot(struct pw_slot *slot)
{
    assert(slot == &slots[5] && slot->nonce == addonforge_nonce);
    slot->kill_requested = 1;
    kill_calls++;
    if (reap_after_kill) forced_eof = clock_ms + 10;
    return 0;
}
static int core_returns; /* asks for a place as soon as its own is free */
static void core_asks(void);
static int admission_sleep(const struct timespec *pause, struct timespec *remaining)
{
    assert(!remaining && pause->tv_sec == 0 && pause->tv_nsec == 10000000);
    assert(!pthread_mutex_trylock(&lock));
    clock_ms += 10;
    if (stop_during_wait) stopping = 1;
    if ((graceful_eof && clock_ms >= graceful_eof) ||
        (forced_eof && clock_ms >= forced_eof))
    {
        assert(!pw_slot_release(&slots[5], generation, addonforge_nonce));
        graceful_eof = forced_eof = 0;
        if (core_returns) core_asks();
    }
    pthread_mutex_unlock(&lock);
    return 0;
}
#define nanosleep admission_sleep
#include "supervisor-admission.inc"
#undef nanosleep
static void core_asks(void)
{
    char *core[] = {"wine", "C:\\Forever\\Addons\\addonforge-core.exe", "serve", NULL};
    struct wine_ps5_title_spawn spawn = {.argv = core, .windows_pid = 300};
    assert(occupied_slots() == 5);
    assert(reserve_spawn_slot(&spawn, 2000) == -1 && errno == EAGAIN);
}

static void fixture(unsigned occupied, int helper)
{
    memset(slots, 0, sizeof(slots));
    for (unsigned i = 0; i < occupied; i++)
        assert(pw_slot_reserve(slots, generation, i + 10, i + 100) == (int)i);
    addonforge_nonce = helper ? slots[5].nonce : 0;
    autostart_nonce = 0;
    stopping = stop_calls = kill_calls = reap_after_kill = stop_during_wait = 0;
    clock_ms = graceful_eof = forced_eof = 0;
    pending_addon_list = 0;
    pending_addon_text = ADDON_TEXT_NONE;
    addon_open = 1;
    addon_notice[0] = 0;
}
static int admit(char *const argv[])
{
    struct wine_ps5_title_spawn spawn = {.argv = argv, .windows_pid = 200};
    pthread_mutex_lock(&lock);
    int index = reserve_spawn_slot(&spawn, 1000);
    pthread_mutex_unlock(&lock);
    return index;
}

/* Battle.net opens a page while the second Battle.net.exe of an automatic
 * start is there for a moment. */
static void automatic_start(void)
{
    char *client[] = {"wine", "Battle.net.exe", "--exec=launch WoWF", "--in-process-gpu", NULL};
    char *client_retail[] = {"wine", "Battle.net.exe", "--exec=launch WoW", NULL};
    char *client_classic[] = {"wine", "Battle.net.exe", "--exec=launch WoWC", NULL};
    char *page[] = {"wine", "Battle.net.exe", "--exec=launch_uid wowf", NULL};
    char *other_game[] = {"wine", "Battle.net.exe", "--exec=launch WoWFX", NULL};
    char *other_program[] = {"wine", "Other.exe", "--exec=launch WoWF", NULL};
    char *no_argument[] = {"wine", "Battle.net.exe", NULL};
    char *renderer[] = {"wine", "C:\\Program Files (x86)\\Battle.net\\Battle.net.exe", "--type=renderer", NULL};
    char *utility[] = {"wine", "Battle.net.exe", "--type=utility", NULL};
    char *core[] = {"wine", "C:\\Forever\\Addons\\addonforge-core.exe", "serve", NULL};
    char *updater[] = {"wine", "Battle.net.exe", "--updatepid=42", NULL};
    char *const *clients[] = {client, client_retail, client_classic};
    char *const *others[] = {page, other_game, other_program, no_argument};

    for (unsigned i = 0; i < 3; i++)
    {
        fixture(5, 0);
        assert(admit(clients[i]) == 5 && autostart_nonce == 1000);
        assert(admit(utility) == -1 && errno == EAGAIN);
        assert(admit(core) == -1 && errno == EAGAIN);
        assert(admit(renderer) == 6 && occupied_slots() == 7 && !clock_ms);
        assert(admit(renderer) == -1 && errno == EAGAIN && !clock_ms);
    }
    for (unsigned i = 0; i < 4; i++)
    {
        fixture(5, 0);
        assert(admit(others[i]) == 5 && !autostart_nonce);
        assert(admit(renderer) == -1 && errno == EAGAIN);
    }
    /* The renderer comes first. */
    fixture(5, 0);
    assert(admit(renderer) == 5 && admit(client) == 6);
    assert(admit(renderer) == -1 && errno == EAGAIN);
    /* The updater still finds the last slot. */
    fixture(5, 0);
    assert(admit(client) == 5 && admit(updater) == 6);
    /* It has ended: its slot is free, or is another process's. */
    fixture(5, 0);
    assert(admit(client) == 5 && !pw_slot_release(&slots[5], generation, 1000));
    assert(pw_slot_reserve(slots, generation, 3000, 300) == 5);
    assert(admit(renderer) == -1 && errno == EAGAIN);
    /* It did not start, is being ended, or everything closes. */
    for (unsigned i = 0; i < 3; i++)
    {
        fixture(5, 0);
        assert(admit(client) == 5);
        if (i == 0) slots[5].failed = 1;
        if (i == 1) slots[5].kill_requested = 1;
        if (i == 2) stopping = 1;
        assert(admit(renderer) == -1 && errno == EAGAIN);
    }
    /* No slot for it: nothing to remember. */
    fixture(7, 0);
    assert(admit(client) == -1 && !autostart_nonce);
}

static void pause_notice_consumer(void)
{
    static struct forever_menu_state menu;
    static struct forever_addon_snapshot late;
    static const enum forever_menu_page pages[] = {
        FOREVER_MENU_WAGO_KEY, FOREVER_MENU_ADDON_CONFIRM, FOREVER_MENU_ADDON_PAGE};
    char text[FOREVER_MENU_TEXT_BYTES];
    for (unsigned i = 0; i < sizeof(pages) / sizeof(pages[0]); i++)
    {
        forever_menu_init(&menu);
        menu.page = pages[i];
        assert(pending_addon_text == ADDON_TEXT_PAUSE && pending_addon_text_epoch == session_epoch);
        late.epoch = session_epoch - 1; /* of the page that the pause closed */
        assert(title_desktop_addons_snapshot(&late) && !pending_addon_list);
        title_desktop_addons_error("late worker error");
        title_desktop_addons_progress("late progress", session_epoch - 1);
        assert(pending_addon_text == ADDON_TEXT_PAUSE && strstr(addon_notice, "Close and reopen Addons"));
        assert(forever_menu_addon_pause(&menu, addon_notice));
        assert(menu.page == FOREVER_MENU_NOTICE);
        forever_menu_render(&menu, text, sizeof(text));
        assert(strstr(text, "Close and reopen Addons") && !strstr(text, "Type key"));
        forever_menu_move(&menu, 1);
        forever_menu_addon_snapshot(&menu, &late);
        forever_menu_addon_error(&menu, "late worker error");
        assert(strstr(menu.status, "Close and reopen Addons"));
        assert(forever_menu_select(&menu).command == FOREVER_MENU_COMMAND_NONE);
        assert(forever_menu_back(&menu).command == FOREVER_MENU_COMMAND_CLOSE);
    }
    menu.page = FOREVER_MENU_MAIN;
    assert(!forever_menu_addon_pause(&menu, addon_notice) && menu.page == FOREVER_MENU_MAIN);
    menu.page = FOREVER_MENU_CLOSED;
    assert(!forever_menu_addon_pause(&menu, addon_notice) && menu.page == FOREVER_MENU_CLOSED);
}
int main(void)
{
    char *renderer[] = {"wine", "Battle.net.exe", "--type=renderer", NULL};
    char *utility[] = {"wine", "Battle.net.exe", "--type=utility", NULL};
    char *updater[] = {"wine", "Battle.net.exe", "--updatepid=42", NULL};
    char *core[] = {"wine", "C:\\Forever\\Addons\\addonforge-core.exe", "serve", NULL};
    char *other_core[] = {"wine", "C:\\Other\\addonforge-core.exe", NULL};
    char *renderer_extra[] = {"wine", "Battle.net.exe", "--type=renderer-extra", NULL};
    char *other_renderer[] = {"wine", "C:\\Other\\tool.exe", "--type=renderer", NULL};
    char *renderer_path[] = {"wine", "C:\\Program Files (x86)\\Battle.net\\BATTLE.NET.exe",
                             "--log-severity=warning", "--type=renderer", NULL};

    fixture(6, 1);
    graceful_eof = 500;
    assert(admit(renderer) == 5);
    assert(stop_calls == 1 && !kill_calls && clock_ms == 500);
    assert(!addon_open && strstr(addon_notice, "Close and reopen Addons"));
    assert(occupied_slots() == 6 && slots[5].nonce == 1000);
    pause_notice_consumer();

    /* The page that starts the service again itself is not closed. */
    fixture(6, 1);
    restarts = 1;
    graceful_eof = 500;
    assert(admit(renderer) == 5 && yield_calls == 1 && !stop_calls && addon_open);
    assert(pending_addon_text == ADDON_TEXT_NONE && !addon_notice[0]);
    /* Nor does the new helper take the place that the renderer waits for. */
    fixture(6, 1);
    core_returns = 1;
    graceful_eof = 500;
    assert(admit(renderer) == 5 && slots[5].nonce == 1000);
    fixture(5, 0);
    assert(admit(core) == 5); /* nobody waits any more */
    core_returns = restarts = 0;

    fixture(6, 1);
    reap_after_kill = 1;
    assert(admit(renderer) == 5);
    assert(stop_calls == 1 && kill_calls == 1 && clock_ms >= 2000 && clock_ms <= 2100);
    fixture(6, 1);
    graceful_eof = 10;
    assert(admit(renderer_path) == 5 && stop_calls == 1 && !kill_calls);

    fixture(6, 1);
    assert(admit(renderer) == -1 && errno == EAGAIN);
    assert(stop_calls == 1 && kill_calls == 1 && clock_ms <= 4000);
    assert(slots[5].occupied && slots[5].nonce == addonforge_nonce); /* no reuse before EOF */

    fixture(6, 0);
    assert(admit(renderer) == -1 && errno == EAGAIN && !stop_calls && !kill_calls);
    assert(admit(updater) == 6 && occupied_slots() == 7); /* updater/game reserve is unchanged */

    fixture(6, 1);
    addonforge_nonce++; /* an old helper identity must never evict a reused slot */
    assert(admit(renderer) == -1 && errno == EAGAIN && !stop_calls && !kill_calls);
    fixture(6, 1);
    assert(admit(utility) == -1 && errno == EAGAIN && !stop_calls && !kill_calls);
    assert(admit(renderer_extra) == -1 && errno == EAGAIN && !stop_calls && !kill_calls);
    assert(admit(other_renderer) == -1 && errno == EAGAIN && !stop_calls && !kill_calls);

    fixture(5, 0);
    assert(admit(core) == 5 && addonforge_nonce == 1000);
    fixture(6, 0);
    assert(admit(core) == -1 && errno == EAGAIN && occupied_slots() == 6);
    assert(admit(other_core) == 6 && !addonforge_nonce); /* fixed managed path only */

    fixture(5, 0);
    assert(admit(renderer) == 5 && !stop_calls && !kill_calls && !clock_ms);
    fixture(6, 1);
    stop_during_wait = 1;
    assert(admit(renderer) == -1 && errno == EAGAIN && !kill_calls);

    automatic_start();

    /* Windows PIDs of the fixture are 100..105; only the last child is up. */
    fixture(6, 1);
    slots[5].control = 3; slots[5].handle = 4; slots[5].unix_pid = 99;
    assert(!pw_supervisor_terminate(105) && kill_calls == 1 && slots[5].kill_requested);
    assert(pw_supervisor_terminate(104) == -1 && errno == ESRCH); /* no control channel yet */
    assert(pw_supervisor_terminate(99) == -1 && errno == ESRCH);  /* a native PID is no match */
    slots[5].failed = 1;
    assert(pw_supervisor_terminate(105) == -1 && errno == ESRCH && kill_calls == 1);
    assert(!pthread_mutex_trylock(&lock));
    pthread_mutex_unlock(&lock);

    puts("supervisor admission: helper yield/forced EOF, stale identity, reserve, terminate and shutdown PASS");
    return 0;
}

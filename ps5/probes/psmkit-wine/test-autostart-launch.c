/* Battle.net starts WoW, the launcher only asks: nothing but the version that was
 * asked for may come of it, and what is refused leaves no trace. */
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include "runtime-relaunch.h"
#include "../../addonforge/wow-autostart.h"

#define PW_RUNTIME_PREFIX FOREVER_PREFIX
static char state[] = "/tmp/forever-autostart-launch-XXXXXX";
#undef FOREVER_STATE
#define FOREVER_STATE state
static pthread_mutex_t game_lock = PTHREAD_MUTEX_INITIALIZER;
static struct pw_game_wire game_wire;
static int game_relaunch_pending, game_refused;
static const struct wow_autostart *game_expected, *autostart_game;
static struct wow_channel game_expected_channel, autostart_channel;
static atomic_int autostart_over, autostart_client;
static int asked, answer, answer_sent, said, thread_error;
static char command_sent[64];

void io_log(const char *format, ...) { (void)format; }
static void title_desktop_notice(const char *text)
{
    assert(strstr(text, "Wrong WoW version") && strlen(text) < 64 && !pthread_mutex_trylock(&game_lock)); /* not under the lock */
    pthread_mutex_unlock(&game_lock);
    said++;
}
static int installed(const char *cwd, const char *requested, char *exe, char *loader, void *context)
{
    (void)cwd; (void)context;
    strcpy(exe, requested);
    strcpy(loader, "loader.dll");
    return 0;
}
#define wow_channel_resolve_files installed
struct forever_addons_worker_boot;
static int forever_addons_control(const char *command, struct forever_addons_worker_boot *boot,
                                  unsigned attempts, unsigned timeout_ms, int *sent)
{
    assert(!boot && attempts == 1 && timeout_ms == 10000 && sent && !*sent);
    assert(game_expected == autostart_game); /* before it is asked */
    snprintf(command_sent, sizeof(command_sent), "%s", command);
    asked++;
    *sent = answer_sent;
    return answer;
}
static int run_now(pthread_t *thread, const pthread_attr_t *attr, void *(*worker)(void *), void *argument)
{
    (void)attr;
    if (thread_error) return thread_error;
    *thread = pthread_self();
    worker(argument);
    return 0;
}
static int detach(pthread_t thread) { (void)thread; return 0; }
#define pthread_create run_now
#define pthread_detach detach
#include "autostart-launch.inc"

static int play(const char *folder, const char *uid)
{
    char image[256], windows_cwd[256], unix_cwd[256];
    char *argv[] = {image, "-launcherlogin", "-uid", (char *)uid, NULL};
    snprintf(windows_cwd, sizeof(windows_cwd), "C:\\Program Files (x86)\\World of Warcraft\\%s\\", folder);
    snprintf(unix_cwd, sizeof(unix_cwd), FOREVER_DRIVE_C "/Program Files (x86)/World of Warcraft/%s/", folder);
    snprintf(image, sizeof(image), "%sWow.exe", windows_cwd);
    return pw_parent_stage_game_launch(argv, windows_cwd, unix_cwd, 1);
}
static int recorded(const char *folder)
{
    char path[WOW_PATH_BYTES];
    assert(!pw_game_record_path(path, sizeof(path), state, folder));
    return !unlink(path);
}
static void begin(int version)
{
    autostart_game = &wow_autostarts[version - 1];
    memset(&autostart_channel, 0, sizeof(autostart_channel));
    strcpy(autostart_channel.folder, autostart_game->folder);
    strcpy(autostart_channel.executable, "Wow.exe");
    snprintf(autostart_channel.windows_cwd, sizeof(autostart_channel.windows_cwd),
             "C:\\Program Files (x86)\\World of Warcraft\\%s", autostart_game->folder);
    snprintf(autostart_channel.unix_cwd, sizeof(autostart_channel.unix_cwd),
             FOREVER_DRIVE_C "/Program Files (x86)/World of Warcraft/%s", autostart_game->folder);
    game_expected = NULL;
    game_relaunch_pending = game_refused = asked = said = answer = thread_error = 0;
    atomic_store(&autostart_over, 0);
    atomic_store(&autostart_client, 3);
    answer_sent = 1;
}

int main(void)
{
    assert(mkdtemp(state));
    for (int version = 1; version <= WOW_AUTOSTARTS; version++)
        for (int other = 1; other <= WOW_AUTOSTARTS; other++)
        {
            const struct wow_autostart *mine = &wow_autostarts[version - 1], *wrong = &wow_autostarts[other - 1];
            char command[64];
            begin(version);
            assert(!forever_title_autostart_launch(3) && asked == 1);
            snprintf(command, sizeof(command), "PLAY %s", mine->uid);
            assert(!strcmp(command_sent, command));
            if (other != version)
            {
                assert(play(wrong->folder, wrong->uid) == EPERM && play(mine->folder, wrong->uid) == EPERM);
                assert(play(wrong->folder, mine->uid) == EPERM);
                assert(!game_relaunch_pending && said == 3 && !recorded(wrong->folder) && !recorded(mine->folder));
            }
            /* The right one still can, and only once. */
            assert(!play(mine->folder, mine->uid) && game_relaunch_pending && recorded(mine->folder));
            assert(play(mine->folder, mine->uid) == EALREADY);
        }
    /* Without an automatic start every version can be played. */
    begin(1);
    assert(!play("_retail_", "wow") && !said && recorded("_retail_"));
    /* That Play was first: nothing is asked any more. */
    assert(forever_title_autostart_launch(3) == -EBUSY && !asked && !game_expected);
    begin(1); /* L1, or Play seen in the log */
    atomic_store(&autostart_over, 1);
    assert(forever_title_autostart_launch(3) == -ECANCELED && !asked && !game_expected);
    for (int client = 0; client < 5; client += 4) /* Battle.net closed, or a new one came */
    {
        begin(1);
        atomic_store(&autostart_client, client);
        assert(forever_title_autostart_launch(3) == -EAGAIN && !asked && !game_expected && !atomic_load(&autostart_over));
    }
    begin(1);
    atomic_store(&autostart_client, 0);
    assert(forever_title_autostart_launch(0) == -EAGAIN && !asked);
    begin(1); /* an update */
    game_refused = 1;
    assert(forever_title_autostart_launch(3) == -EBUSY && !asked && !game_expected);
    /* It surely did not reach Battle.net: the user may play anything again. */
    begin(1);
    answer = -ECONNREFUSED;
    answer_sent = 0;
    assert(!forever_title_autostart_launch(3) && !game_expected && !play("_retail_", "wow"));
    begin(1);
    thread_error = EAGAIN;
    assert(forever_title_autostart_launch(3) == -EAGAIN && !game_expected && !play("_retail_", "wow"));
    /* No answer: it may still come. */
    begin(1);
    answer = -ETIMEDOUT;
    assert(!forever_title_autostart_launch(3) && game_expected && play("_retail_", "wow") == EPERM);
    assert(!play("_forever_", "wowf"));
    recorded("_retail_");
    recorded("_forever_");
    assert(forever_addons_refused("ERR 5\n") && forever_addons_refused("ERR -5\n"));
    assert(!forever_addons_refused("") && !forever_addons_refused("ERR ") && !forever_addons_refused("ERR \n"));
    assert(!forever_addons_refused("ERR 5") && !forever_addons_refused("ERR 5\nx") && !forever_addons_refused("OK\n"));
    assert(!rmdir(state));
    puts("automatic WoW start: only the version that was asked for PASS");
    return 0;
}

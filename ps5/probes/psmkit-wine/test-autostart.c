/* Automatic WoW start: which Battle.net log is followed and what it has to say. */
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
static int cut_after = -1; /* a folder that cannot be read to its end */
static struct dirent *cut_readdir(DIR *directory)
{
    if (!cut_after) { errno = EIO; return NULL; }
    if (cut_after > 0) cut_after--;
    return readdir(directory);
}
#define readdir cut_readdir
#include "autostart.h"

static const struct wow_autostart *const forever = &wow_autostarts[0];
static char folder[] = "/tmp/forever-autostart-XXXXXX";
static void put(const char *name)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/%s", folder, name);
    int fd = open(path, O_CREAT | O_WRONLY, 0644);
    assert(fd >= 0 && !close(fd));
}
static void write_log(const char *path, const char *text, size_t size)
{
    int fd = open(path, O_CREAT | O_WRONLY | O_APPEND, 0644);
    assert(fd >= 0 && write(fd, text, size) == (ssize_t)size && !close(fd));
}
static void say(struct autostart_log *log, const char *text) { autostart_log_read(log, text, strlen(text)); }

#define OLD "battle.net-20270102T093610.764767.log"
#define NEW "battle.net-20270102T141715.824678.log"
#define STATE "D 2027-01-02 14:17:19.621326 [ProductState] {Main} InstallState (wowf): currentOperation="
#define INSTALLED " currentOperationStatus=Paused installed=1 hasInstallModificationOptions=1\n"
#define CHECKED "D 2027-01-02 14:17:29.717000 [InstallManager] {Main} Game finished versioning wowf\n"
#define SIGNED_IN "I 2027-01-02 14:17:25.472670 [BNLogin] {Main} Logged into Battle.net successfully. |bnet=1\n"
#define PAGE(game) "D 2027-01-02 14:17:24.777700 [GameController] {Main} Active product set to: WoW_" game "\r\n"
#define PLAY "I 2027-01-02 14:18:04.657000 [GameLaunchController] {Main} LaunchBinary: uid=wowf selectedRegion=EU\n"

static void test_which_log(void)
{
    struct autostart_log log = {.game = forever};
    char name[sizeof(log.name)], missing[300], path[256];
    snprintf(missing, sizeof(missing), "%s/none", folder);
    assert(!autostart_log_newer(&log, missing, name)); /* the first start of Battle.net */
    assert(!autostart_log_newer(&log, folder, name));
    put("libcef-20280102T093610.764767.log");
    put("battle.net-crash.log");
    put("battle.net-20290102T093610.764767.log.old");
    put("battle.net-20290102T093610.764767-a-name-that-does-not-fit-in-the-buffer.log");
    assert(!autostart_log_newer(&log, folder, name));
    put(OLD);
    put("battle.net-20270101T201222.069661.log");
    assert(autostart_log_newer(&log, folder, name) == 1 && !strcmp(name, OLD));
    autostart_log_follow(&log, name); /* armed: this one is of an earlier start */
    assert(!autostart_log_newer(&log, folder, name) && !autostart_log_ready(&log));
    put(NEW);
    assert(autostart_log_newer(&log, folder, name) == 1 && !strcmp(name, NEW));
    /* It could not be opened and is gone again: never back to the old one. */
    snprintf(path, sizeof(path), "%s/" NEW, folder);
    assert(!unlink(path) && !autostart_log_newer(&log, folder, name) && !strcmp(log.name, OLD));
    snprintf(path, sizeof(path), "%s/" OLD, folder);
    assert(autostart_log_newer(&log, path, name) == -ENOTDIR);
}

static void test_what_it_says(void)
{
    static const char all[] = "D first line\n" STATE "Install currentOperationStatus=New\n"
        STATE "UpToDate" INSTALLED PAGE("wowf") SIGNED_IN CHECKED;
    struct autostart_log log = {.game = forever};
    /* Any order counts, and each is needed. */
    static const char *const needed[] = {STATE "UpToDate" INSTALLED, CHECKED, SIGNED_IN, PAGE("wowf")};
    for (unsigned first = 0; first < 4; first++)
    {
        autostart_log_follow(&log, NEW);
        for (unsigned i = 0; i < 4; i++)
        {
            assert(!autostart_log_ready(&log));
            say(&log, needed[(first + i) % 4]);
        }
        assert(autostart_log_ready(&log));
    }
    say(&log, STATE "Update currentOperationStatus=Running installed=1 x\n"); /* an update began */
    assert(!autostart_log_ready(&log));
    say(&log, STATE "UpToDate" INSTALLED);
    assert(autostart_log_ready(&log));
    say(&log, "D [ProductState] {Main} InstallState (wow): currentOperation=Update installed=1\n"); /* Retail */
    say(&log, "D [ProductState] {Main} InstallState (wowf): GameLaunching=1\n");
    assert(autostart_log_ready(&log));
    say(&log, STATE "UpToDate currentOperationStatus=Paused installed=0 x\n");
    assert(!autostart_log_ready(&log));
    say(&log, STATE "UpToDate currentOperationStatus=Paused installed=10 x\n");
    assert(!autostart_log_ready(&log));
    say(&log, STATE "UpToDate" INSTALLED PLAY);
    assert(log.launched && !autostart_log_ready(&log));
    /* Battle.net restarted: signed out until its new log says otherwise. */
    autostart_log_follow(&log, NEW);
    assert(!log.launched && !autostart_log_ready(&log) && !strcmp(log.name, NEW));

    say(&log, "D [InstallManager] {Main} Game finished versioning wowfx\n");
    assert(!log.checked);
    say(&log, "D [InstallManager] {Main} Game finished versioning wowf\r\n");
    assert(log.checked);

    /* The log is read while it is written: every split, and byte by byte. */
    for (size_t split = 0; split < sizeof(all); split++)
    {
        autostart_log_follow(&log, NEW);
        autostart_log_read(&log, all, split);
        assert(autostart_log_ready(&log) == (split == sizeof(all) - 1));
        autostart_log_read(&log, all + split, sizeof(all) - 1 - split);
        assert(autostart_log_ready(&log));
    }
    autostart_log_follow(&log, NEW);
    for (size_t i = 0; i < sizeof(all) - 1; i++) autostart_log_read(&log, all + i, 1);
    assert(autostart_log_ready(&log));
    /* Half a line of the last log does not go on in the next one. */
    autostart_log_follow(&log, NEW);
    autostart_log_read(&log, SIGNED_IN, 60);
    autostart_log_follow(&log, NEW);
    say(&log, &SIGNED_IN[60]);
    assert(!log.signed_in);
    /* A very long line only loses its end. */
    for (int i = 0; i < 100000; i++) autostart_log_read(&log, "x", 1);
    autostart_log_read(&log, "\0\n", 2);
    say(&log, SIGNED_IN);
    assert(log.signed_in);
}

/* As the launcher does it. A new log or none that can be told is published at once. */
static int poll_log(struct autostart_log *log, const char *folder)
{
    static atomic_int ready;
    char name[sizeof(log->name)];
    int changed = autostart_log_newer(log, folder, name), last = atomic_load(&ready);
    int client = autostart_log_poll(log, folder, &ready);
    assert(atomic_load(&ready) == (changed ? 0 : last));
    atomic_store(&ready, client);
    return client;
}
/* Battle.net that restarts, as the launcher sees it. */
static void test_restarts(void)
{
    static const char ready[] = STATE "UpToDate" INSTALLED CHECKED SIGNED_IN PAGE("wowf");
    struct autostart_log log = {.game = forever, .file = -1};
    char home[64], a[128], b[128], c[128], gone[128];
    snprintf(home, sizeof(home), "%s/restarts", folder);
    snprintf(gone, sizeof(gone), "%s/gone", folder);
    snprintf(a, sizeof(a), "%s/battle.net-20270102T100000.000000.log", home);
    snprintf(b, sizeof(b), "%s/battle.net-20270102T110000.000000.log", home);
    snprintf(c, sizeof(c), "%s/battle.net-20270102T120000.000000.log", home);
    assert(!poll_log(&log, home) && !mkdir(home, 0755) && !poll_log(&log, home));
    write_log(a, ready, 20);
    assert(!poll_log(&log, home));
    write_log(a, ready + 20, sizeof(ready) - 21);
    assert(poll_log(&log, home) == 1 && poll_log(&log, home) == 1);
    /* The next log cannot be opened (no file at its end): the last one does not count. */
    assert(!symlink(gone, b));
    for (int i = 0; i < 3; i++) assert(!poll_log(&log, home));
    write_log(a, CHECKED, sizeof(CHECKED) - 1);
    assert(!poll_log(&log, home));
    assert(!unlink(b) && !poll_log(&log, home)); /* nor when that is gone again */
    /* It opens, and is ready at once: another Battle.net all the same. */
    write_log(b, ready, sizeof(ready) - 1);
    assert(poll_log(&log, home) == 2);
    /* One that has not said anything yet, and a folder that cannot be read. */
    write_log(c, "", 0);
    assert(!poll_log(&log, home));
    write_log(c, ready, sizeof(ready) - 1);
    assert(!poll_log(&log, a) && poll_log(&log, home) == 3);
    write_log(c, PLAY, sizeof(PLAY) - 1);
    assert(!poll_log(&log, home) && log.launched);
    close(log.file);
}

/* Each version with the logs of all of them: only its own lines count. */
static void test_versions(void)
{
    char text[512];
    for (int own = 0; own < WOW_AUTOSTARTS; own++)
        for (int said = 0; said < WOW_AUTOSTARTS; said++)
            for (int part = 0; part < 4; part++) /* this one line is about `said` */
            {
                const struct wow_autostart *mine = &wow_autostarts[own], *other = &wow_autostarts[said];
                struct autostart_log log = {.game = mine};
                snprintf(text, sizeof(text), "InstallState (%s): currentOperation=UpToDate S installed=1 x\n",
                         part == 0 ? other->uid : mine->uid);
                say(&log, text);
                snprintf(text, sizeof(text), "Game finished versioning %s\r\n", part == 1 ? other->uid : mine->uid);
                say(&log, text);
                snprintf(text, sizeof(text), "Active product set to: %s\r\n", part == 2 ? other->active : mine->active);
                say(&log, text);
                say(&log, SIGNED_IN);
                assert(autostart_log_ready(&log) == (own == said || part == 3));
            }
    /* Another page, also when the user is back before the launcher looks. */
    struct autostart_log log = {.game = forever};
    say(&log, STATE "UpToDate" INSTALLED CHECKED SIGNED_IN PAGE("retail"));
    assert(!autostart_log_ready(&log) && !log.left); /* not the user's: it was never open */
    say(&log, PAGE("wowf") PAGE("wowf"));
    assert(autostart_log_ready(&log) && !log.left);
    say(&log, PAGE("retail") PAGE("wowf"));
    assert(!autostart_log_ready(&log) && log.left);
    /* Exactly where a long line is cut off, a longer name could go on. */
    for (int extra = -1; extra < 2; extra++)
    {
        struct autostart_log cut = {.game = forever};
        static const char end[] = "Active product set to: WoW_wowf";
        memset(text, 'x', sizeof(text));
        size_t at = sizeof(cut.line) - 1 - (sizeof(end) - 1) + (size_t)extra;
        memcpy(text + at, end, sizeof(end) - 1);
        autostart_log_read(&cut, text, at + sizeof(end) - 1);
        say(&cut, "\n");
        assert(cut.active == (extra < 0));
    }
}

static void install(const char *name, const char *product, const char *program)
{
    char path[512];
    snprintf(path, sizeof(path), "mkdir -p '%s/drive_c/Program Files (x86)/World of Warcraft/%s'", folder, name);
    assert(!system(path));
#define IN_VERSION(file) snprintf(path, sizeof(path), "%s/drive_c/Program Files (x86)/World of Warcraft/%s/%s", folder, name, file)
    IN_VERSION(".flavor.info");
    if (product)
    {
        char text[128];
        unlink(path);
        write_log(path, text, (size_t)snprintf(text, sizeof(text), "Product Flavor!STRING:0\n%s\n", product));
    }
    if (!program) return;
    IN_VERSION(program);
    write_log(path, "MZ", 2);
    path[strlen(path) - 4] = 0;
    strcat(path, "_loader.dll");
    write_log(path, "MZ", 2);
#undef IN_VERSION
}
static void test_installed(void)
{
    static struct autostart_installed installed;
    assert(!autostart_installed_read(folder, &installed) && !installed.versions); /* no WoW at all */
    install("_forever_", "wowf", "Wow.exe");
    install("_retail_", NULL, NULL); /* left over from a removed one */
    install("_classic_beta_", "wow_classic_beta", "WowB.exe");
    install("_ptr_", "wowt", "WowT.exe");
    assert(!autostart_installed_read(folder, &installed) && installed.versions == 2);
    assert(!strcmp(installed.channel[0].folder, "_forever_") && !strcmp(installed.channel[0].executable, "Wow.exe"));
    install("_retail_", "wow", "Wow.exe");
    install("_classic_", "wow_classic", "WowClassic.exe");
    install("_classic_era_", "wow_classic_era", "WowClassic.exe");
    install("_anniversary_", "wow_anniversary", "WowClassic.exe");
    assert(!autostart_installed_read(folder, &installed) && installed.versions == 62);
    install("_anniversary_", "wow_classic_anniversary", NULL); /* its other name */
    assert(!autostart_installed_read(folder, &installed) && installed.versions == 62);
    install("_classic_era_", "wow_classic", NULL); /* says that it is another one */
    install("_classic_", NULL, "WowX.exe");
    assert(!autostart_installed_read(folder, &installed) && installed.versions == 2 + 4 + 8 + 32);
    for (int after = 0; after < 6; after++) /* part of the list is none of it */
    {
        cut_after = after;
        assert(autostart_installed_read(folder, &installed) == -EIO && !installed.versions);
    }
    cut_after = -1;
    /* Two folders that Windows cannot tell apart, a good one and any other. */
    for (int good = 0; good < 2; good++)
    {
        struct wow_channel channel = {.folder = "_forever_", .product = "wowf", .executable = "Wow.exe", .unix_loader = "x"};
        memset(&installed, 0, sizeof(installed));
        assert(!autostart_installed_visit(&channel, &installed) && installed.versions == 2 && !installed.twice);
        strcpy(channel.folder, "_Forever_");
        if (!good) channel.executable[0] = 0;
        assert(!autostart_installed_visit(&channel, &installed) && installed.twice == 2);
    }
    assert(wow_autostart_find("wow", 3) == 2 && wow_autostart_find("wow_classic", 11) == 3);
    assert(!wow_autostart_find("wow_classi", 10) && !wow_autostart_find("WOW", 3) && !wow_autostart_find("", 0) &&
           !wow_autostart_find("wow_ptr", 7) && !wow_autostart_find("on", 2));
}

/* With a log of a console: says what was found in it. */
static int read_file(const char *path)
{
    struct autostart_log log = {.game = forever};
    char data[4096];
    size_t size;
    FILE *file = fopen(path, "rb");
    if (!file) return 1;
    while ((size = fread(data, 1, sizeof(data), file))) autostart_log_read(&log, data, size);
    fclose(file);
    printf("signed_in=%d checked=%d up_to_date=%d launched=%d active=%d left=%d %s\n", log.signed_in, log.checked,
           log.up_to_date, log.launched, log.active, log.left, path + (strlen(path) > 37 ? strlen(path) - 37 : 0));
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2) return read_file(argv[1]);
    assert(mkdtemp(folder));
    test_which_log();
    test_what_it_says();
    test_restarts();
    test_versions();
    test_installed();
    char command[64];
    snprintf(command, sizeof(command), "rm -r %s", folder);
    assert(!system(command));
    puts("autostart: PASS");
    return 0;
}

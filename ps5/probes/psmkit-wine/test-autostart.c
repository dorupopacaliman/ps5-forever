/* Automatic WoW start: which Battle.net log is followed and what it has to say. */
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include "autostart.h"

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
#define PLAY "I 2027-01-02 14:18:04.657000 [GameLaunchController] {Main} LaunchBinary: uid=wowf selectedRegion=EU\n"

static void test_which_log(void)
{
    struct autostart_log log = {0};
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
        STATE "UpToDate" INSTALLED SIGNED_IN CHECKED;
    struct autostart_log log;
    /* Any order counts, and each is needed. */
    static const char *const needed[] = {STATE "UpToDate" INSTALLED, CHECKED, SIGNED_IN};
    for (unsigned first = 0; first < 3; first++)
    {
        autostart_log_follow(&log, NEW);
        for (unsigned i = 0; i < 3; i++)
        {
            assert(!autostart_log_ready(&log));
            say(&log, needed[(first + i) % 3]);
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
    static const char ready[] = STATE "UpToDate" INSTALLED CHECKED SIGNED_IN;
    struct autostart_log log = {.file = -1};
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

/* With a log of a console: says what was found in it. */
static int read_file(const char *path)
{
    struct autostart_log log = {0};
    char data[4096];
    size_t size;
    FILE *file = fopen(path, "rb");
    if (!file) return 1;
    while ((size = fread(data, 1, sizeof(data), file))) autostart_log_read(&log, data, size);
    fclose(file);
    printf("signed_in=%d checked=%d up_to_date=%d launched=%d %s\n", log.signed_in, log.checked,
           log.up_to_date, log.launched, path + (strlen(path) > 37 ? strlen(path) - 37 : 0));
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2) return read_file(argv[1]);
    assert(mkdtemp(folder));
    test_which_log();
    test_what_it_says();
    test_restarts();
    char command[64];
    snprintf(command, sizeof(command), "rm -r %s", folder);
    assert(!system(command));
    puts("autostart: PASS");
    return 0;
}

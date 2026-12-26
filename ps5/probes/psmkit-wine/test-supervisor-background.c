/* The production supervisor starting children in the background, against a
 * simulated system whose processes are threads that speak the real handshake. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "protocol.h"
#include "../localproc/probe.h"

#define PW_RUNTIME_HEADLESS 1
#define PW_RUNTIME_GPU 1
static const char child_path[] = "/app0/game-child.bin";
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t children_changed = PTHREAD_COND_INITIALIZER;
static pthread_t reaper, background_thread;
static struct pw_slot slots[PW_CHILDREN];
static uint64_t generation;
static int stopping, started, quiescing, quiesce_error, background_busy, background_joinable, game_ended;
static int64_t shutdown_grace, shutdown_deadline;
struct spawn_service { int fd; uint64_t nonce; };

static void quiet_log(const char *format, ...) { (void)format; }
#define io_log quiet_log
int sceKernelDebugOutText(int channel, const char *text) { (void)channel; (void)text; return 0; }
static int32_t sceKernelAvailableFlexibleMemorySize(size_t *size) { *size = 1; return 0; }
static void count_descriptors(unsigned *files, unsigned *sockets, unsigned *other)
{
    *files = *sockets = *other = 0;
}
static void log_file_breakdown(const char *when) { (void)when; }
static void *serve_child_spawns(void *arg)
{
    struct spawn_service *service = arg;
    char byte;
    while (read(service->fd, &byte, 1) > 0);
    close(service->fd);
    free(service);
    return NULL;
}

/* The simulated system */
#define PROCESSES 4096
static struct { int control; atomic_int killed; } processes[PROCESSES];
static pthread_mutex_t system_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int next_handle, running, creating, overlaps, created, kills, create_ms = 60, create_fails, child_fails;
static char seen_argv[64], seen_cwd[64];

static void pause_ms(int ms)
{
    struct timespec time = {.tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000l};
    nanosleep(&time, NULL);
}
static void *process_main(void *arg)
{
    int handle = (int)(intptr_t)arg, fd = processes[handle].control, server, channel;
    int64_t deadline = io_now_ms() + PW_OVERALL_MS;
    struct pw_p1c_bootstrap bootstrap;
    struct pw_control message;
    char byte = 'S';
    if (child_fails || io_transfer(fd, &bootstrap, sizeof(bootstrap), 0, deadline)) goto done;
    assert(!pw_p1c_bootstrap_validate(&bootstrap, generation, bootstrap.nonce));
    pw_control_init(&message, PW_BOOTSTRAP_REPLY, bootstrap.generation, bootstrap.nonce);
    if (io_transfer(fd, &message, sizeof(message), 1, deadline)) goto done;
    if ((server = pw_receive_fd(fd, deadline)) < 0) goto done;
    pw_control_init(&message, PW_HELLO, bootstrap.generation, bootstrap.nonce);
    message.pid = 100000000 + handle;
    if (!io_transfer(fd, &message, sizeof(message), 1, deadline) &&
        (channel = pw_receive_fd(fd, deadline)) >= 0)
    {
        char *argv[PW_ARGC + 1];
        pw_p1c_argv(&bootstrap, argv);
        pthread_mutex_lock(&system_lock);
        snprintf(seen_argv, sizeof(seen_argv), "%.30s|%.30s", argv[0], argv[1]);
        snprintf(seen_cwd, sizeof(seen_cwd), "%.60s", bootstrap.cwd);
        pthread_mutex_unlock(&system_lock);
        assert(send(server, &byte, 1, MSG_NOSIGNAL) == 1 || processes[handle].killed || errno == EPIPE);
        while (read(fd, &byte, 1) > 0);
        close(channel);
    }
    close(server);
done:
    pthread_mutex_lock(&system_lock);
    processes[handle].control = -1;
    pthread_mutex_unlock(&system_lock);
    close(fd);
    running--;
    return NULL;
}
static int32_t sceSystemServiceAddLocalProcessForPsmKit(const char *path, const char *const argv[],
                                                        const struct local_process_param *param)
{
    pthread_t thread;
    int handle;
    assert(!strcmp(path, child_path) && argv[1] && argv[2] && !argv[3]);
    if (atomic_fetch_add(&creating, 1)) overlaps++;
    pause_ms(create_ms);
    creating--;
    if (create_fails) return -5;
    handle = next_handle++;
    assert(handle < PROCESSES);
    processes[handle].control = dup(param->socket_fd);
    assert(processes[handle].control >= 0);
    running++;
    created++;
    assert(!pthread_create(&thread, NULL, process_main, (void *)(intptr_t)handle));
    pthread_detach(thread);
    return handle;
}
static int32_t sceSystemServiceKillLocalProcessForPsmKit(int32_t handle)
{
    assert(handle >= 0 && handle < next_handle);
    kills++;
    pthread_mutex_lock(&system_lock);
    processes[handle].killed = 1;
    if (processes[handle].control >= 0) shutdown(processes[handle].control, SHUT_RDWR);
    pthread_mutex_unlock(&system_lock);
    return 0;
}
/* Lets the reaper look at a slot before its background thread has begun. */
static atomic_int thread_delay_ms;
struct delayed_thread { void *(*run)(void *); void *arg; };
static void *delayed_thread_main(void *arg)
{
    struct delayed_thread thread = *(struct delayed_thread *)arg;
    free(arg);
    pause_ms(thread_delay_ms);
    return thread.run(thread.arg);
}
static int delayed_thread_create(pthread_t *id, const pthread_attr_t *attr, void *(*run)(void *), void *arg)
{
    struct delayed_thread *thread = malloc(sizeof(*thread));
    assert(thread);
    *thread = (struct delayed_thread){run, arg};
    return pthread_create(id, attr, delayed_thread_main, thread);
}
#define pthread_create delayed_thread_create
#include "supervisor-background.inc"
#undef pthread_create

/* Checks */
static unsigned occupied(void)
{
    pthread_mutex_lock(&lock);
    unsigned count = occupied_slots();
    pthread_mutex_unlock(&lock);
    return count;
}
static unsigned descriptors(void)
{
    unsigned count = 0;
    for (int fd = 0; fd < 1024; fd++) count += fcntl(fd, F_GETFD) >= 0;
    return count;
}
#define WAIT(condition) do { int64_t end = io_now_ms() + 5000; \
    while (!(condition)) { assert(io_now_ms() < end); pause_ms(1); } } while (0)

static int start(unsigned pid, int background, int *server)
{
    char *argv[] = {"wine", "Agent.exe", NULL}, cwd[] = "/data";
    struct wine_ps5_title_spawn spawn = {.size = sizeof(spawn), .windows_pid = pid, .argv = argv,
                                         .unix_cwd = cwd, .background = background};
    int pair[2], error;
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    spawn.server_socket = pair[0];
    error = pw_supervisor_spawn(&spawn);
    memset(cwd, 'x', sizeof(cwd) - 1); /* the caller's memory is its own again */
    argv[1] = "gone";
    if (!background || error) assert(!close(pair[0]));
    *server = pair[1];
    return error;
}
/* What the wineserver sees: 'S' from a child that connected, or 0 for EOF. */
static int server_event(int server)
{
    struct pollfd wait = {.fd = server, .events = POLLIN};
    char byte = 0;
    assert(poll(&wait, 1, 5000) == 1);
    ssize_t size = read(server, &byte, 1);
    assert(size >= 0);
    return size ? byte : 0;
}
static void end(unsigned pid, int server)
{
    assert(!pw_supervisor_terminate(pid));
    while (server_event(server));
    close(server);
}
static void settle(unsigned before)
{
    WAIT(!occupied() && !running && !background_busy);
    WAIT(descriptors() == before);
}

static void restart(void)
{
    stopping = quiescing = game_ended = 0;
    assert(!pw_supervisor_init());
}
/* While the game is ending: one start is under way, another waits for it. */
static void *late_starts(void *unused)
{
    int first, second;
    (void)unused;
    pause_ms(1800);
    assert(!start(41, 1, &first));
    WAIT(creating);
    assert(start(42, 1, &second) == EAGAIN);
    assert(!server_event(first) && !server_event(second));
    close(first); close(second);
    return NULL;
}

int main(void)
{
    pthread_t late;
    int server, other, full[PW_CHILDREN];
    int64_t now;
    alarm(100);
    assert(!pw_supervisor_init());
    unsigned before = descriptors();

    /* The caller goes on at once; the child still gets everything it needs. */
    now = io_now_ms();
    create_ms = 200;
    assert(!start(1, 1, &server) && io_now_ms() - now < 100 && occupied() == 1);
    assert(server_event(server) == 'S' && io_now_ms() - now >= 200);
    pthread_mutex_lock(&system_lock);
    assert(!strcmp(seen_argv, "wine|Agent.exe") && !strcmp(seen_cwd, "/data"));
    pthread_mutex_unlock(&system_lock);
    end(1, server);
    settle(before);
    assert(pw_supervisor_terminate(1) == -1 && errno == ESRCH);

    /* Ended before the system has created it. */
    now = io_now_ms();
    kills = 0;
    assert(!start(2, 1, &server));
    WAIT(creating);
    assert(!pw_supervisor_terminate(2) && io_now_ms() - now < 100 && !kills);
    assert(!server_event(server) && kills == 1);
    close(server);
    settle(before);

    /* Also before the background thread runs at all: nothing is created. */
    thread_delay_ms = 50;
    created = 0;
    assert(!start(2, 1, &server));
    pause_ms(30);
    assert(occupied() == 1 && !pw_supervisor_terminate(2) && !server_event(server));
    thread_delay_ms = 0;
    assert(!created);
    close(server);
    settle(before);

    /* The system refuses, or the child ends before it has said hello. */
    create_ms = 20;
    kills = 0;
    create_fails = 1;
    assert(!start(3, 1, &server) && !server_event(server) && !kills);
    close(server);
    settle(before);
    assert(start(3, 0, &server) == EIO && !server_event(server));
    close(server);
    settle(before);
    create_fails = 0;
    child_fails = 1;
    assert(!start(4, 1, &server) && !server_event(server) && kills == 1);
    close(server);
    settle(before);
    child_fails = 0;

    /* No free slot: refused at once, and the caller keeps the socket. */
    for (int i = 0; i < PW_CHILDREN; i++)
    {
        assert(!start(10 + i, i & 1, &full[i]));
        if (i & 1) WAIT(creating); /* the next start arrives meanwhile */
    }
    assert(start(5, 1, &server) == EAGAIN && !server_event(server));
    close(server);
    for (int i = 0; i < PW_CHILDREN; i++) end(10 + i, full[i]);
    settle(before);
    assert(!overlaps); /* one native creation at a time, as before */

    /* The app closes, or ends its children, while one is being created. */
    create_ms = 100;
    assert(!start(20, 0, &other) && !start(21, 1, &server));
    WAIT(creating);
    pw_supervisor_end_children();
    assert(!server_event(server) && server_event(other) == 'S' && !server_event(other));
    close(server); close(other);
    settle(before);
    assert(!start(22, 1, &server));
    pw_supervisor_shutdown();
    assert(!occupied() && !background_joinable && !server_event(server));
    close(server);
    WAIT(!running);
    assert(start(23, 1, &server) == EAGAIN);
    close(server);
    restart();
    settle(before);

    assert(!start(24, 1, &server));
    WAIT(creating);
    assert(!pw_supervisor_quiesce_children() && !occupied() && !server_event(server));
    close(server);
    pw_supervisor_shutdown();
    restart();
    settle(before);

    create_ms = 500;
    assert(!start(40, 0, &other) && !pthread_create(&late, NULL, late_starts, NULL));
    pw_supervisor_wait_children();
    assert(!occupied() && !pthread_join(late, NULL));
    while (server_event(other));
    close(other);
    pw_supervisor_shutdown();
    restart();
    settle(before);

    /* End it at any moment of the start. */
    create_ms = 2;
    for (int i = 0; i < 400; i++)
    {
        struct timespec delay = {.tv_nsec = (i % 100) * 50000};
        assert(!start(1000 + i, 1, &server));
        nanosleep(&delay, NULL);
        assert(!pw_supervisor_terminate(1000 + i));
        while (server_event(server));
        close(server);
    }
    settle(before);
    pw_supervisor_shutdown();
    assert(!overlaps);
    puts("supervisor background start: return, cancel, failures, full, order, game exit, shutdown and races PASS");
    return 0;
}

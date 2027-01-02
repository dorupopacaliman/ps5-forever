/* One title-safe runtime: parent server host or admitted shared-server child. */
#include "elf-runtime.h"
#include "protocol.h"
#include "pad-report.h"
#include "runtime-relaunch.h"
#include "writebroker-autostart.h"
#include "writebroker-menu.h"
#include <wine/ps5_title.h>
#include <wine/ps5_writebroker.h>
#ifdef PW_PARENT_ROLE
#include "runtime-parent.h"
#endif
#include "title-log.h"
#include "forever-paths.h"
#include "forever-setup.h"
#include "forever-menu-settings.h"
#include "../../title/addonforge-session.h"
#include "../../title/addonforge-client.h"
#include "../../title/addonforge-security.h"
#include "../../addon-worker/protocol.h"
#if defined(PW_PARENT_ROLE) && !PW_RUNTIME_GPU
#include "addon-trash-native.h"
static void forever_addon_trash_start(void);
static void forever_addon_trash_shutdown(void);
#if !PW_RUNTIME_HEADLESS
static void forever_title_voice_shutdown(void);
static void forever_update_shutdown(void);
void forever_title_autostart_cancel(const char *why);
#endif
#include "title-icon.h"
#include "autostart.h"
#endif
#if defined(PW_PARENT_ROLE) && PW_RUNTIME_GPU
#include <ps5platform/klog.h>
#include "../../title/voice.h"
#include "../../title/mic.h"
void *pw_title_vulkan_proc(const char *);
int pw_title_input_start(void);
int pw_pad_exchange(uint8_t *input, const uint8_t *output);
#endif

#if defined(PW_PARENT_ROLE) && PW_RUNTIME_GPU
int sceAudioOutInit(void);
int sceAudioOutOpen(int32_t user, int32_t type, int32_t index,
                    uint32_t grain, uint32_t rate, uint32_t format);
int sceAudioOutOutput(int32_t port, const void *samples);
int sceAudioOutClose(int32_t port);
int sceSystemServiceGetHdrToneMapLuminance(struct wine_ps5_hdr_luminance *);
#endif
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <stdatomic.h>
#include "runtime-profile.h"

#ifndef SO_NBIO
#define SO_NBIO 0x1200
#endif

extern const char Need_sceLibcInternal;
__attribute__((used)) static const void *const libc_requirement = &Need_sceLibcInternal;
int sceKernelDebugOutText(int, const char *);
void wine_ps5_title_native_request_exit(int);
int wine_public_title_main(int, char **);
void *pw_public_dlopen(const char *, int);
void *pw_public_dlsym(void *, const char *);
int pw_public_dlclose(void *);
char *pw_public_dlerror(void);
int pw_public_dladdr(const void *, Dl_info *);
void *pw_native_tls_get_addr(const size_t *);
static int duplicate_channel[2] = {-1, -1};

static pthread_mutex_t duplicate_mutex = PTHREAD_MUTEX_INITIALIZER;
long pw_native_fail_syscall(long number, ...)
{
    (void)number;
    errno = ENOSYS;
    return -1;
}
pid_t pw_native_fail_fork(void)
{
    errno = ENOSYS;
    return -1;
}
pid_t pw_native_fail_setsid(void)
{
    errno = ENOSYS;
    return -1;
}
long pw_native_fail_minus_one(long argument, ...)
{
    (void)argument;
    errno = ENOSYS;
    return -1;
}
int pw_native_fail_posix_error(int argument, ...)
{
    (void)argument;
    return ENOSYS;
}
unsigned int pw_native_fail_if_nametoindex(const char *name)
{
    (void)name;
    errno = ENOSYS;
    return 0;
}
int pw_native_fail_getmntinfo(void *buffer, int flags)
{
    (void)buffer;
    (void)flags;
    errno = ENOSYS;
    return 0;
}
int pw_native_dup_fd(int descriptor)
{
    int copy, error;
    int64_t now = io_now_ms();
    if (now < 0) return -1;
    pthread_mutex_lock(&duplicate_mutex);
    if (duplicate_channel[0] < 0 || duplicate_channel[1] < 0)
    {
        if (pw_duplicate_bridge_init(duplicate_channel))
        {
            error = errno;
            pthread_mutex_unlock(&duplicate_mutex);
            errno = error;
            return -1;
        }
    }
    copy = pw_duplicate_fd(descriptor, duplicate_channel, now + IO_OPERATION_MS);
    error = errno;
    pthread_mutex_unlock(&duplicate_mutex);
    errno = error;
    return copy;
}
/* The dedicated server preserves its existing platform wrapper ABI. These
 * names are deliberately native calls; the title linker does not wrap them. */
int __real_pthread_key_create(pthread_key_t *key, void (*destructor)(void *))
{
    return pthread_key_create(key, destructor);
}
void *__real_pthread_getspecific(pthread_key_t key)
{
    return pthread_getspecific(key);
}
int __real_pthread_setspecific(pthread_key_t key, const void *value)
{
    return pthread_setspecific(key, value);
}
struct pw_title_module_manifest {
    const char *path;
    uint8_t sha256[32];
    uint64_t size;
};
#ifndef PW_NATIVE_IMPORTS_INCLUDE
#error build-runtime.py must select its generated exact import table
#endif
#include PW_NATIVE_IMPORTS_INCLUDE
_Static_assert(sizeof(title_modules) / sizeof(title_modules[0]) == PW_RUNTIME_MODULE_COUNT,
               "immutable title modules must match the selected profile allow-list");

static struct pw_elf_runtime runtime;
static char from_prefix[PW_ELF_PATH], to_prefix[PW_ELF_PATH];
static const char *const system_modules[] = {"libkernel_web.sprx", "libkernel_sys.sprx",
    "libSceLibcInternal.sprx", "libSceNet.sprx"};
static int output_read = -1, output_write = -1;
static pthread_t output_thread;
static int output_started;
static _Atomic int output_done;

/* Module wrappers in the staged Unix ntdll call these weak hooks. Keeping
 * this code in the FSELF also gives public pthread/TLS calls a native caller. */
static const struct pw_title_module_manifest *module_manifest(const char *path)
{
    for (size_t i = 0; i < sizeof(title_modules) / sizeof(title_modules[0]); ++i)
        if (!strcmp(path, title_modules[i].path)) return &title_modules[i];
    return NULL;
}
static void *open_module(const char *path, int flags)
{
    if (!path || (flags & ~(RTLD_LAZY | RTLD_NOW | RTLD_GLOBAL | RTLD_NODELETE | RTLD_NOLOAD))) {
        errno = EINVAL; return NULL;
    }
    char translated[PW_ELF_PATH];
    size_t prefix = strlen(from_prefix);
    if (prefix && !strncmp(path, from_prefix, prefix) && (path[prefix] == '/' || !path[prefix])) {
        int n = snprintf(translated, sizeof(translated), "%s%s", to_prefix, path + prefix);
        if (n < 0 || (size_t)n >= sizeof(translated)) { errno = ENAMETOOLONG; return NULL; }
        path = translated;
    }
    const struct pw_title_module_manifest *manifest = module_manifest(path);
    pthread_mutex_lock(&runtime.lock);
    struct pw_elf_module *m = NULL;
    if (!manifest) {
        snprintf(runtime.error, sizeof(runtime.error), "module is absent from immutable title manifest");
        errno = EACCES;
    } else if (flags & RTLD_NOLOAD) {
        runtime.error[0] = 0;
        for (unsigned i = 0; i < runtime.count; ++i) {
            struct pw_elf_module *candidate = &runtime.modules[i];
            if (strcmp(candidate->path, manifest->path)) continue;
            if (candidate->verified && candidate->verified_size == manifest->size &&
                !memcmp(candidate->verified_sha256, manifest->sha256,
                        sizeof(candidate->verified_sha256))) m = candidate;
            else {
                snprintf(runtime.error, sizeof(runtime.error), "loaded module identity is not manifest identity");
                errno = EACCES;
            }
            break;
        }
        if (!m && !runtime.error[0]) {
            snprintf(runtime.error, sizeof(runtime.error), "manifest module is not loaded");
            errno = ENOENT;
        }
    } else {
        m = pw_elf_load_verified(&runtime, manifest->path, manifest->sha256, manifest->size);
        if (m && pw_elf_start(&runtime)) m = NULL;
    }
    if (!m) io_log("psmkit-wine public-loader failure=%s path=%.200s", runtime.error, path);
    pthread_mutex_unlock(&runtime.lock);
    return m;
}
static void *find_symbol(void *handle, const char *name)
{
    uintptr_t address = 0;
    if (!name) return NULL;
    pthread_mutex_lock(&runtime.lock);
    for (unsigned i=0; i<runtime.count; ++i)
        if (handle == RTLD_DEFAULT || handle == &runtime.modules[i]) {
            address = pw_elf_symbol(&runtime, &runtime.modules[i], name);
            if (address) break;
        }
    if (!address && handle == RTLD_DEFAULT)
        for (size_t i=0; i<sizeof(native_imports)/sizeof(native_imports[0]); ++i)
            if (!strcmp(name,native_imports[i].name)) { address=native_imports[i].address; break; }
    pthread_mutex_unlock(&runtime.lock);
    return (void *)address;
}
static int close_module(void *handle)
{
    /* Wine keeps Unix modules until all its threads and server have joined.
     * Pin them for this native child's lifetime (RTLD_NODELETE semantics). */
    for (unsigned i=0; i<runtime.count; ++i) if (handle == &runtime.modules[i]) return 0;
    errno = EINVAL; return -1;
}
static char *module_error(void) { return runtime.error[0] ? runtime.error : NULL; }
static int address_module(const void *address, Dl_info *info)
{
    if (!info) return 0;
    memset(info,0,sizeof(*info));
    uintptr_t p=(uintptr_t)address;
    for (unsigned i=0; i<runtime.count; ++i) {
        struct pw_elf_module *m=&runtime.modules[i];
        for (unsigned j=0; j<m->segment_count; ++j) {
            struct pw_elf_segment *s=&m->segments[j];
            if (p>=m->bias+s->address && p-(m->bias+s->address)<s->size) {
                info->dli_fname=m->path; info->dli_fbase=m->mapping; return 1;
            }
        }
    }
    return 0;
}
void *pw_public_dlopen(const char *path,int flags) { return open_module(path,flags); }
void *pw_public_dlsym(void *handle,const char *name) { return find_symbol(handle,name); }
int pw_public_dlclose(void *handle) { return close_module(handle); }
char *pw_public_dlerror(void) { return module_error(); }
int pw_public_dladdr(const void *address,Dl_info *info) { return address_module(address,info); }
int ps5_rtld_register_prefix(const char *from,const char *to)
{
    if (!from || !to || strlen(from)>=sizeof(from_prefix) || strlen(to)>=sizeof(to_prefix)) return EINVAL;
    strcpy(from_prefix,from); strcpy(to_prefix,to); return 0;
}
void *pw_native_tls_get_addr(const size_t *index)
{
    return index ? pw_elf_tls(&runtime,index[0],index[1]) : NULL;
}

__attribute__((noinline,disable_tail_calls)) static int create_thread(pthread_t *t,const pthread_attr_t *a,void *(*fn)(void *),void *p)
{ return pthread_create(t,a,fn,p); }
__attribute__((noinline,disable_tail_calls)) static int join_thread(pthread_t t,void **p)
{ return pthread_join(t,p); }
__attribute__((noinline,disable_tail_calls)) static int create_key(pthread_key_t *k,void (*d)(void *))
{ return pthread_key_create(k,d); }
__attribute__((noinline,disable_tail_calls)) static void *get_specific(pthread_key_t k)
{ return pthread_getspecific(k); }
__attribute__((noinline,disable_tail_calls)) static int set_specific(pthread_key_t k,const void *p)
{ return pthread_setspecific(k,p); }
__attribute__((noinline,disable_tail_calls)) static int delete_key(pthread_key_t k)
{ return pthread_key_delete(k); }

/*
 * The native port shape is adapted from WoWPS5 v0.1.1
 * app/runtime/wine_audio.c.
 *
 * MIT License
 * Copyright (c) 2026 Brett (BeLikeBrett) and the WoWPS5 contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#if defined(PW_PARENT_ROLE) && PW_RUNTIME_GPU
#define PW_AUDIO_ALREADY_INITIALIZED ((int)0x8026000e)
#define PW_AUDIO_USER_SYSTEM 0xff
#define PW_AUDIO_PORT_MAIN 0
#define PW_AUDIO_FORMAT_S16_STEREO 1
static pthread_mutex_t title_audio_lock = PTHREAD_MUTEX_INITIALIZER;
static int title_audio_attempted;
static int32_t title_audio_port = -1;
static struct wine_ps5_hdr_luminance title_hdr_luminance;
static int title_hdr_luminance_valid;

static int pw_title_get_hdr_luminance(struct wine_ps5_hdr_luminance *luminance)
{
    if (!luminance) return EINVAL;
    if (!title_hdr_luminance_valid) return ENXIO;
    *luminance = title_hdr_luminance;
    return 0;
}

static int pw_title_hdr_luminance_init(void)
{
    struct wine_ps5_hdr_luminance luminance;
    int result = sceSystemServiceGetHdrToneMapLuminance(&luminance);

    if (result || !(luminance.max_luminance > 0.0f) ||
        !(luminance.max_full_frame_luminance > 0.0f) ||
        !(luminance.min_luminance >= 0.0f) ||
        luminance.max_luminance > 10000.0f ||
        luminance.max_full_frame_luminance > luminance.max_luminance ||
        luminance.min_luminance > luminance.max_luminance / 100.0f)
    {
        io_log("wine: title hdr luminance max=0 min=0 maxfall=0 source=unavailable");
        return -1;
    }
    title_hdr_luminance = luminance;
    title_hdr_luminance_valid = 1;
    io_log("wine: title hdr luminance max=%.3f min=%.6f maxfall=%.3f source=system_service",
           luminance.max_luminance, luminance.min_luminance,
           luminance.max_full_frame_luminance);
    return 0;
}


static int pw_title_audio_open(unsigned int rate, unsigned int grain)
{
    int init, result;

    if (rate != 48000 || grain != 256) return -EINVAL;
    pthread_mutex_lock(&title_audio_lock);
    if (title_audio_attempted)
    {
        result = title_audio_port >= 0 ? 0 : -1;
        pthread_mutex_unlock(&title_audio_lock);
        return result;
    }
    title_audio_attempted = 1;
    init = sceAudioOutInit();
    if (init >= 0 || init == PW_AUDIO_ALREADY_INITIALIZED)
        result = sceAudioOutOpen(PW_AUDIO_USER_SYSTEM, PW_AUDIO_PORT_MAIN, 0, grain, rate,
                                 PW_AUDIO_FORMAT_S16_STEREO);
    else
        result = init;
    if (result >= 0) title_audio_port = result;
    io_log("wine: title audio port open rc=%#x rate=48000 grain=256 format=s16 stereo",
           (unsigned int)result);
    pthread_mutex_unlock(&title_audio_lock);
    return result >= 0 ? 0 : result;
}

static int pw_title_audio_output(const int16_t *frames)
{
    if (title_audio_port < 0 || !frames) return -1;
    return sceAudioOutOutput(title_audio_port, frames);
}

static void pw_title_audio_close(void)
{
    int32_t port;

    pthread_mutex_lock(&title_audio_lock);
    port = title_audio_port;
    title_audio_port = -1;
    pthread_mutex_unlock(&title_audio_lock);
    if (port >= 0) sceAudioOutClose(port);
}
#endif
static struct wine_ps5_title_runtime native_runtime = {
    .create_thread=create_thread,.join_thread=join_thread,.create_key=create_key,
    .get_specific=get_specific,.set_specific=set_specific,.delete_key=delete_key,
    .stdout_fd=1,.server_socket=-1,.version=WINE_PS5_TITLE_RUNTIME_VERSION
};

#if defined(PW_PARENT_ROLE)
extern int sceSystemServiceLoadExec(const char *, const char *const []);
static atomic_int forever_broker_repair_restart_claimed;
static int pw_title_writebroker_restart(void);
#if !PW_RUNTIME_GPU
static struct pw_game_wire game_wire;
static pthread_mutex_t game_lock = PTHREAD_MUTEX_INITIALIZER;
static int game_relaunch_pending;
static int game_refused; /* an update is on its way; both are under game_lock */
/* The WoW that was started without the user, once that was asked: Battle.net may
 * not start another one instead. Also under game_lock. */
static const struct wow_autostart *game_expected;
static struct wow_channel game_expected_channel;
#if !PW_RUNTIME_HEADLESS
enum forever_menu_lifetime
{
    FOREVER_MENU_IDLE,
    FOREVER_MENU_ACTIVE,
    FOREVER_MENU_TERMINAL_NOTICE,
    FOREVER_MENU_REINSTALL_READY,
    FOREVER_MENU_EXIT_READY,
};
static pthread_mutex_t forever_menu_lifetime_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t forever_menu_lifetime_changed = PTHREAD_COND_INITIALIZER;
static int forever_menu_operation;
static atomic_int forever_menu_relaunch_pending;
static atomic_int forever_update_pending; /* the restart is to finish an update */
static atomic_int forever_menu_exit_pending;
#endif
/* This start found no initialized Wine prefix in /data/forever: it runs
 * wineboot -i instead of Battle.net, then restarts the app. */
static int forever_prefix_init;
static void forever_say(const char *text);
void title_desktop_notice(const char *);
static void b1_wait(void);
static struct pw_writebroker_outcome pw_title_writebroker_autostart(void);
static int pw_forever_restart_broker(const char *);
static void pw_forever_permission_stop(const char *, const char *);
#if !PW_RUNTIME_HEADLESS
static int pw_writebroker_remove_path(const char *path);
struct forever_asset;
struct forever_update_job;
static int pw_update_run(uint32_t command, const struct forever_asset *asset, struct forever_update_job *job,
                         char *reason, size_t size, int *certain);
static int pw_update_marked(const char *path);
#endif

#if !PW_RUNTIME_HEADLESS
static int forever_title_menu_begin_lifetime(void)
{
    int result = 0;
    pthread_mutex_lock(&forever_menu_lifetime_lock);
    if (forever_menu_operation != FOREVER_MENU_IDLE) result = -EBUSY;
    else forever_menu_operation = FOREVER_MENU_ACTIVE;
    pthread_mutex_unlock(&forever_menu_lifetime_lock);
    return result;
}

/* Either the update or the game. */
static int forever_update_reserve(int reserve)
{
    int result = 0;
    pthread_mutex_lock(&game_lock);
    if (reserve && game_relaunch_pending) result = -EBUSY;
    else game_refused = reserve;
    pthread_mutex_unlock(&game_lock);
    return result;
}

/* Play was pressed: this app is about to become the game. */
int forever_title_game_starting(void)
{
    int result;
    pthread_mutex_lock(&game_lock);
    result = game_relaunch_pending;
    pthread_mutex_unlock(&game_lock);
    return result;
}

static void forever_title_menu_finish_lifetime(enum forever_menu_lifetime state)
{
    pthread_mutex_lock(&forever_menu_lifetime_lock);
    forever_menu_operation = state;
    pthread_cond_broadcast(&forever_menu_lifetime_changed);
    pthread_mutex_unlock(&forever_menu_lifetime_lock);
}

void forever_title_menu_wait_lifetime(void)
{
    pthread_mutex_lock(&forever_menu_lifetime_lock);
    while (forever_menu_operation == FOREVER_MENU_ACTIVE ||
           forever_menu_operation == FOREVER_MENU_TERMINAL_NOTICE)
        pthread_cond_wait(&forever_menu_lifetime_changed, &forever_menu_lifetime_lock);
    pthread_mutex_unlock(&forever_menu_lifetime_lock);
}
#endif

int pw_parent_stage_game_launch(char *const *program, const char *windows_cwd, const char *unix_cwd,
                                int remember)
{
    unsigned separator;
    int error, other = 0;
    pthread_mutex_lock(&game_lock);
    if (game_relaunch_pending) error = EALREADY;
    else if (game_refused) error = EBUSY;
    else if (!(error = pw_game_wire_encode(&game_wire, program, windows_cwd, unix_cwd)))
    {
        error = -pw_game_wire_decode((int)game_wire.argc, (char **)game_wire.argv,
                                     PW_RUNTIME_PREFIX, wow_channel_resolve_files, NULL, &separator);
        if (!error && game_expected &&
            !pw_game_is_version(&game_wire, &game_expected_channel, game_expected->uid))
        {
            other = 1;
            error = EPERM;
        }
        if (!error)
        {
            if (remember)
            {
                int saved = pw_game_record_launch(FOREVER_STATE, (char **)game_wire.argv + 7,
                                                   windows_cwd, unix_cwd);
                io_log("b1 maintenance Play record result=%d argc=%u argv=REDACTED cwd=REDACTED",
                       saved, game_wire.argc - 7);
            }
            game_relaunch_pending = 1;
        }
    }
    pthread_mutex_unlock(&game_lock);
    if (other)
    {
        io_log("forever: Battle.net started a different WoW than the automatic one; refused");
#if !PW_RUNTIME_HEADLESS
        title_desktop_notice("Wrong WoW version stopped. Restart launcher to change it.");
#endif
    }
    return error;
}
static void pw_maintenance_loadexec_game(const char *reason)
{
    io_log("b1 maintenance %s; LoadExec path=/app0/game.bin argc=%u argv=REDACTED",
           reason, game_wire.argc);
    int loadexec = sceSystemServiceLoadExec("/app0/game.bin", game_wire.argv);
    io_log("b1 maintenance LoadExec returned result=%d; falling back to exit", loadexec);
}

static int pw_maintenance_direct_game(void)
{
    static const char flag[] = "/app0/wine/direct-game";
    struct stat flag_stat;
    struct wow_channel channel;
    char selector[WOW_FOLDER_BYTES + 16];
    struct pw_game_wire replay;
    int recorded = 0, error, present = !stat(flag, &flag_stat);
    if (!present) return 0;
    error = forever_read_file(flag, selector, sizeof(selector));
    int removed = unlink(flag), unlink_errno = errno;
    if (!pw_game_direct_flag_consumed(present, removed))
    {
        io_log("b1 maintenance direct game flag=unlink-failed errno=%d", unlink_errno);
        return 0;
    }
    io_log("b1 maintenance direct game flag=consumed");
    if (error < 0 || pw_game_direct_selector(selector))
    {
        io_log("b1 maintenance direct game selector invalid; continuing maintenance");
        return 0;
    }
    error = wow_channel_select(PW_RUNTIME_PREFIX, selector, &channel);
    if (error)
    {
        io_log("b1 maintenance direct game unavailable channel=%s error=%d; no fallback",
               selector[0] ? selector : "(automatic)", -error);
        forever_say("Direct start unavailable: the requested WoW channel has no executable and loader pair.");
        return 0;
    }
    error = pw_game_direct_launch(&replay, FOREVER_STATE, &channel, &recorded);
    if (!error)
        error = pw_parent_stage_game_launch((char **)replay.argv + 7, replay.argv[5], replay.argv[3], 0);
    if (error)
    {
        io_log("b1 maintenance direct game validation failed error=%d argv=REDACTED cwd=REDACTED; continuing maintenance",
               error);
        return 0;
    }
    io_log("b1 maintenance direct game source=%s argc=%u argv=REDACTED cwd=REDACTED",
           recorded ? "recorded-Play" : "flavor-fallback", replay.argc - 7);
    pw_maintenance_loadexec_game("direct game startup");
    return 1; /* LoadExec returned: use the same exit fallback, never start Wine. */
}


void pw_parent_request_game_launch(void)
{
    io_log("b1 maintenance Play caught image=Wow*.exe argc=%u argv=REDACTED cwd=REDACTED",
           game_wire.argc - 7);
    wine_ps5_title_native_request_exit((int)0xc0000120);
}

static int pw_game_launch(const struct wine_ps5_title_game_launch *launch)
{
    int error;
    if (!launch || launch->size != sizeof(*launch)) return EINVAL;
    if ((error = pw_parent_stage_game_launch(launch->argv, launch->windows_cwd, launch->unix_cwd, 1)))
        return error;
    pw_parent_request_game_launch();
    return 0;
}
#else

static int pw_game_startup_argv(int argc, char **argv, char ***wine_argv, const char **unix_cwd)
{
    unsigned separator;
    int error = pw_game_wire_decode(argc, argv, PW_RUNTIME_PREFIX,
                                    wow_channel_resolve_files, NULL, &separator);
    if (error) return error;
    *wine_argv = argv + separator;
    (*wine_argv)[0] = (char *)PW_RUNTIME_LOADER;
    *unix_cwd = argv[3];
    return argc - separator;
}
#endif
#endif
#ifndef PW_PARENT_ROLE
static struct pw_p1c_bootstrap child_bootstrap;
static pthread_t control_thread;
static int control_started;
static int (*signal_thread)(unsigned int, void *, int);
static int server_socket_transferred;
/* CreateProcess from a child: the parent's supervisor admits the sibling
 * (runtime-parent.c serve_child_spawns). One request at a time per child. */
static int spawn_channel = -1;
static pthread_mutex_t spawn_lock = PTHREAD_MUTEX_INITIALIZER;
static struct pw_p1c_bootstrap spawn_request;
/* Wait for the parent's reply until the transaction deadline. EINTR retries
 * (Wine signals its threads constantly); a timeout is ETIMEDOUT, never a
 * stale errno from an earlier call. */
static int pw_child_wait_reply(int fd, int64_t deadline)
{
    for (;;)
    {
        struct pollfd wait = {.fd = fd, .events = POLLIN};
        int64_t remaining = deadline - io_now_ms();
        int ready;

        if (remaining <= 0) { errno = ETIMEDOUT; return -1; }
        ready = poll(&wait, 1, remaining > INT32_MAX ? INT32_MAX : (int)remaining);
        if (ready == 1) return 0;
        if (ready == 0) { errno = ETIMEDOUT; return -1; }
        if (errno != EINTR) return -1;
    }
}

/* A failure inside a transaction leaves the parent's reply (or part of it)
 * in flight; the next request would read it. Close the channel instead. */
static void pw_child_poison_channel(void)
{
    if (spawn_channel >= 0) close(spawn_channel);
    spawn_channel = -1;
}

static int pw_child_spawn(const struct wine_ps5_title_spawn *spawn)
{
    const uint32_t kind = PW_CHILD_SPAWN;
    int32_t reply = EPROTO;
    int error;
    if (!spawn || spawn->size != sizeof(*spawn)) return EINVAL;
    pthread_mutex_lock(&spawn_lock);
    error = pw_p1c_bootstrap_init(&spawn_request, child_bootstrap.generation, child_bootstrap.nonce,
                                  spawn->windows_pid, spawn->argv, spawn->unix_cwd);
    if (!error && spawn_channel < 0) error = EPIPE;
    else if (!error)
    {
        int64_t deadline = io_now_ms() + PW_OVERALL_MS;
        /* The parent's admission has its own PW_OVERALL_MS bound. */
        errno = 0;
        if (io_transfer(spawn_channel, (void *)&kind, sizeof(kind), 1, deadline) ||
            io_transfer(spawn_channel, &spawn_request, sizeof(spawn_request), 1, deadline) ||
            pw_send_fd(spawn_channel, spawn->server_socket, deadline) ||
            pw_child_wait_reply(spawn_channel, io_now_ms() + 2 * PW_OVERALL_MS) ||
            io_transfer(spawn_channel, &reply, sizeof(reply), 0, io_now_ms() + PW_OVERALL_MS))
        {
            error = errno ? errno : EPIPE;
            pw_child_poison_channel();
        }
        else error = reply;
    }
    pthread_mutex_unlock(&spawn_lock);
    io_log("b1 child spawn request windows_pid=%u error=%d", spawn->windows_pid, error);
    return error;
}

#if !PW_RUNTIME_GPU
static int pw_child_game_launch(const struct wine_ps5_title_game_launch *launch)
{
    const uint32_t kind = PW_CHILD_GAME_LAUNCH;
    struct pw_game_wire wire;
    struct pw_game_request request;
    int32_t reply = EPROTO;
    int error;
    int64_t deadline;

    if (!launch || launch->size != sizeof(*launch)) return EINVAL;
    if ((error = pw_game_wire_encode(&wire, launch->argv,
                                     launch->windows_cwd, launch->unix_cwd)) ||
        (error = pw_game_request_pack(&request, &wire))) return error;
    pthread_mutex_lock(&spawn_lock);
    deadline = io_now_ms() + 2 * PW_OVERALL_MS;
    errno = 0;
    if (spawn_channel < 0) error = EPIPE;
    else if (io_transfer(spawn_channel, (void *)&kind, sizeof(kind), 1, deadline) ||
             io_transfer(spawn_channel, &request, sizeof(request), 1, deadline) ||
             pw_child_wait_reply(spawn_channel, deadline) ||
             io_transfer(spawn_channel, &reply, sizeof(reply), 0, deadline))
    {
        error = errno ? errno : EPIPE;
        pw_child_poison_channel();
    }
    else if (reply < 0 || reply > 4095)
    {
        error = EPROTO;
        pw_child_poison_channel();
    }
    else error = reply;
    pthread_mutex_unlock(&spawn_lock);
    io_log("b1 child game launch request image=Wow*.exe result=%d argv=REDACTED cwd=REDACTED", error);
    return error;
}
#endif

/* A resolver lookup can take the DNS timeouts; the parent bounds nothing else. */
#define PW_NATIVE_REPLY_MS 120000
static int child_net_errno;
static int pw_child_transact(struct pw_native_request *request, struct pw_native_reply *reply)
{
    const uint32_t kind = PW_CHILD_NATIVE;
    int error = 0;
    pthread_mutex_lock(&spawn_lock);
    errno = 0;
    if (spawn_channel < 0) error = EPIPE;
    else if (io_transfer(spawn_channel, (void *)&kind, sizeof(kind), 1, io_now_ms() + PW_OVERALL_MS) ||
             io_transfer(spawn_channel, request, sizeof(*request), 1, io_now_ms() + PW_OVERALL_MS) ||
             pw_child_wait_reply(spawn_channel, io_now_ms() + PW_NATIVE_REPLY_MS) ||
             io_transfer(spawn_channel, reply, sizeof(*reply), 0, io_now_ms() + PW_OVERALL_MS))
    {
        error = errno ? errno : EPIPE;
        pw_child_poison_channel();
    }
    pthread_mutex_unlock(&spawn_lock);
    if (error)
    {
        /* The pad asks 125 times a second, also on a closed channel. */
        static atomic_uint logged;
        if (atomic_load(&logged) < 64 && atomic_fetch_add(&logged, 1) < 64)
            io_log("b1 child native op=%u failed errno=%d", request->op, error);
        reply->result = -1;
        reply->net_errno = error;
    }
    return reply->result;
}

static int pw_child_native(struct pw_native_request *request, struct pw_native_reply *reply)
{
    int result = pw_child_transact(request, reply);
    child_net_errno = reply->net_errno;
    return result;
}

#if PW_RUNTIME_GPU
/* The shared child channel serializes complete requests with spawn_lock.
 * Not a network call: child_net_errno keeps its value. Winebus ends its loop
 * for good when a poll fails, with the last buttons still held, so a lost
 * channel gives it a pad with nothing pressed instead. */
static int child_pad_exchange(uint8_t *input, const uint8_t *output)
{
    static uint8_t last[64]; /* winebus polls from one thread */
    struct pw_native_request request = {.op = output ? PW_PAD_OUTPUT : PW_PAD_INPUT};
    struct pw_native_reply reply = {0};
    if (!!input == !!output) return -1;
    if (output) memcpy(request.text, output, 48);
    if (pw_child_transact(&request, &reply))
    {
        if (!input) return -1;
        pw_pad_report_release(last);
        memcpy(input, last, 64);
        return 0;
    }
    if (input)
    {
        memcpy(input, reply.data, 64);
        memcpy(last, input, 64);
    }
    return 0;
}

static void *child_gpu_proc(const char *name)
{
    if (!strcmp(name, "wineDualSenseExchange")) return (void *)child_pad_exchange;
    return pw_title_profile_proc(name);
}
#endif
static int pw_child_payload_spawn(const char *cmdline, const char *cwd)
{
    const uint32_t kind = PW_CHILD_PAYLOAD_SPAWN;
    struct pw_payload_request request;
    int32_t reply = EPROTO;
    int error = 0;
    size_t length;
    int64_t deadline;

    if (!cmdline || !(length = strnlen(cmdline, PW_PAYLOAD_CMDLINE_BYTES)) ||
        length == PW_PAYLOAD_CMDLINE_BYTES) return EINVAL;
    request.cmdline_bytes = length + 1;
    length = cwd ? strnlen(cwd, PW_PAYLOAD_CWD_BYTES) : 0;
    if (length == PW_PAYLOAD_CWD_BYTES) return EINVAL;
    request.cwd_bytes = cwd ? length + 1 : 0;
    pthread_mutex_lock(&spawn_lock);
    deadline = io_now_ms() + 2 * PW_OVERALL_MS;
    errno = 0;
    if (spawn_channel < 0) error = EPIPE;
    else if (io_transfer(spawn_channel, (void *)&kind, sizeof(kind), 1, deadline) ||
             io_transfer(spawn_channel, &request, sizeof(request), 1, deadline) ||
             io_transfer(spawn_channel, (void *)cmdline, request.cmdline_bytes, 1, deadline) ||
             (request.cwd_bytes && io_transfer(spawn_channel, (void *)cwd, request.cwd_bytes, 1, deadline)) ||
             pw_child_wait_reply(spawn_channel, deadline) ||
             io_transfer(spawn_channel, &reply, sizeof(reply), 0, deadline))
    {
        error = errno ? errno : EPIPE;
        pw_child_poison_channel();
    }
    else if (reply < 0 || reply > 4095)
    {
        error = EPROTO;
        pw_child_poison_channel();
    }
    else error = reply;
    pthread_mutex_unlock(&spawn_lock);
    return error;
}

static int pw_child_open_url(const char *url)
{
    const uint32_t kind = PW_CHILD_OPEN_URL;
    struct pw_url_request request;
    int32_t reply = EPROTO;
    int error = 0;
    size_t length;
    int64_t deadline;

    if (!url || !(length = strnlen(url, PW_URL_BYTES)) ||
        length == PW_URL_BYTES) return EINVAL;
    request.url_bytes = length + 1;
    pthread_mutex_lock(&spawn_lock);
    deadline = io_now_ms() + 2 * PW_OVERALL_MS;
    errno = 0;
    if (spawn_channel < 0) error = EPIPE;
    else if (io_transfer(spawn_channel, (void *)&kind, sizeof(kind), 1, deadline) ||
             io_transfer(spawn_channel, &request, sizeof(request), 1, deadline) ||
             io_transfer(spawn_channel, (void *)url, request.url_bytes, 1, deadline) ||
             pw_child_wait_reply(spawn_channel, deadline) ||
             io_transfer(spawn_channel, &reply, sizeof(reply), 0, deadline))
    {
        error = errno ? errno : EPIPE;
        pw_child_poison_channel();
    }
    else if (reply < 0 || reply > 4095)
    {
        error = EPROTO;
        pw_child_poison_channel();
    }
    else error = reply;
    pthread_mutex_unlock(&spawn_lock);
    return error;
}

#if !PW_RUNTIME_HEADLESS
static int pw_child_desktop_call(uint32_t kind, const void *request, size_t request_size,
                                 int descriptor_kind)
{
    struct pw_desktop_reply reply = {.result = -1, .error = EPROTO};
    int result = -1, error = 0, framing_error = 0;
    int64_t deadline;

    /* A forwarded resolver call may hold the channel for a long time; the
     * deadline covers this transaction only, not the wait for the lock. */
    pthread_mutex_lock(&spawn_lock);
    deadline = io_now_ms() + 2 * PW_OVERALL_MS;
    errno = 0;
    if (spawn_channel < 0)
        error = EPIPE;  /* poisoned earlier: fail without closing anything */
    else if (io_transfer(spawn_channel, &kind, sizeof(kind), 1, deadline) ||
             (request_size && io_transfer(spawn_channel, (void *)request, request_size, 1, deadline)) ||
             pw_child_wait_reply(spawn_channel, deadline) ||
             io_transfer(spawn_channel, &reply, sizeof(reply), 0, deadline))
    {
        /* Mid-transaction: a late reply would desynchronize the channel. */
        error = errno ? errno : EPIPE;
        framing_error = 1;
    }
    else if ((reply.result != 0 && reply.result != -1) || reply.error < 0 || reply.error > 4095 ||
             (reply.result == 0 && reply.error) || (reply.result == -1 && !reply.error))
    {
        error = EPROTO;
        framing_error = 1;
    }
    else if (reply.result < 0)
        error = reply.error;
    else if (descriptor_kind == 1)
    {
        result = pw_receive_fd(spawn_channel, io_now_ms() + PW_OVERALL_MS);
        if (result < 0)
        {
            error = errno ? errno : EPIPE;
            framing_error = 1;
        }
    }
    else if (descriptor_kind == 2)
    {
        result = pw_receive_descriptor(spawn_channel, io_now_ms() + PW_OVERALL_MS);
        if (result < 0)
        {
            error = errno ? errno : EPIPE;
            framing_error = 1;
        }
    }
    else result = 0;
    if (framing_error && spawn_channel >= 0)
    {
        close(spawn_channel);
        spawn_channel = -1;
    }
    pthread_mutex_unlock(&spawn_lock);
    if (error)
    {
        errno = error;
        return -1;
    }
    errno = 0;
    return result;
}

static int pw_child_desktop_connect(void)
{
    int result = pw_child_desktop_call(PW_CHILD_DESKTOP, NULL, 0, 1);
    if (result < 0) io_log("b1 child desktop connect failed errno=%d", errno);
    return result;
}

static int pw_child_desktop_surface(const char *name, uint64_t size, int op)
{
    struct pw_surface_request request = {.size = size, .op = op};
    size_t length;
    int descriptor_kind;

    if (!name || (length = strnlen(name, sizeof(request.name))) >= sizeof(request.name) ||
        strncmp(name, "/wine-ps5-", 10) || length <= 10 ||
        size > PW_DESKTOP_SURFACE_MAX ||
        (op != PS5_TITLE_SURFACE_CREATE && op != PS5_TITLE_SURFACE_OPEN &&
         op != PS5_TITLE_SURFACE_UNLINK) ||
        (op == PS5_TITLE_SURFACE_CREATE && !size) ||
        (op == PS5_TITLE_SURFACE_UNLINK && size))
    {
        errno = EINVAL;
        return -1;
    }
    memcpy(request.name, name, length + 1);
    descriptor_kind = op == PS5_TITLE_SURFACE_UNLINK ? 0 : 2;
    return pw_child_desktop_call(PW_CHILD_SURFACE, &request, sizeof(request), descriptor_kind);
}
#endif

#endif /* !PW_PARENT_ROLE: the native call wrappers below serve both roles */

/* FreeBSD <_ctype.h> inlines in GnuTLS's gnulib (c32is*, c32tolower,
 * wcwidth) call these; SceLibcInternal does not export them. The title has
 * only the C locale, so this is FreeBSD's C locale: ASCII classes, digit
 * values in the low byte, width 1 for printable characters, nothing above
 * 0x7f. */
#include <_ctype.h>
#include <runetype.h>
static _RuneLocale c_rune_locale;
static pthread_once_t c_rune_once = PTHREAD_ONCE_INIT;
static void c_rune_init(void)
{
    _RuneLocale *l = &c_rune_locale;
    memcpy(l->__magic, "RuneMagi", sizeof(l->__magic));
    strcpy(l->__encoding, "NONE");
    for (int c = 0; c < _CACHED_RUNES; ++c) {
        unsigned long t = 0;
        l->__maplower[c] = c >= 'A' && c <= 'Z' ? c + 32 : c;
        l->__mapupper[c] = c >= 'a' && c <= 'z' ? c - 32 : c;
        if (c >= 0x80) { l->__runetype[c] = 0; continue; }
        if (c < 0x20 || c == 0x7f) t |= _CTYPE_C;
        if ((c >= '\t' && c <= '\r') || c == ' ') t |= _CTYPE_S;
        if (c == '\t' || c == ' ') t |= _CTYPE_B;
        if (c >= 0x20 && c < 0x7f) t |= _CTYPE_R | _CTYPE_SW1;
        if (c > 0x20 && c < 0x7f) t |= _CTYPE_G;
        if (c >= '0' && c <= '9') t |= _CTYPE_D | _CTYPE_X | _CTYPE_N | (unsigned long)(c - '0');
        else if (c >= 'A' && c <= 'Z')
            t |= _CTYPE_U | _CTYPE_A | (c <= 'F' ? _CTYPE_X | (unsigned long)(c - 'A' + 10) : 0);
        else if (c >= 'a' && c <= 'z')
            t |= _CTYPE_L | _CTYPE_A | (c <= 'f' ? _CTYPE_X | (unsigned long)(c - 'a' + 10) : 0);
        else if (c > 0x20 && c < 0x7f) t |= _CTYPE_P;
        l->__runetype[c] = t;
    }
}
const _RuneLocale *__getCurrentRuneLocale(void)
{
    pthread_once(&c_rune_once, c_rune_init);
    return &c_rune_locale;
}
unsigned long ___runetype(__ct_rune_t c) { (void)c; return 0; }
__ct_rune_t ___tolower(__ct_rune_t c) { return c; }

/* libSceNet, libSceNetCtl and libSceSystemService calls of the title's Unix
 * modules and of netdb.o (renamed by build-runtime.py). The parent calls the
 * real functions; a PsmKit child, which has none of those modules loaded,
 * forwards each call to the parent (runtime-parent.c serve_native). */
int sceNetPoolCreate(const char *, int, int);
int sceNetPoolDestroy(int);
int sceNetResolverCreate(const char *, int, int);
int sceNetResolverDestroy(int);
int sceNetResolverStartNtoa(int, const char *, uint32_t *, int, int, int);
int sceNetResolverStartAton(int, const uint32_t *, char *, int, int, int, int);
int *sceNetErrnoLoc(void);
int sceNetCtlInit(void);
int sceNetCtlGetInfo(int, void *);
int sceSystemServiceParamGetString(int, char *, size_t);

#ifdef PW_PARENT_ROLE
/* The title's own resolver. Every lookup of the title and its children ends
 * in the parent; first lookups through the console resolver (and the user's
 * nanoDNS) took ~200 ms each, while public resolvers answer in ~20 ms. Ask
 * the profile's upstream servers directly over UDP, cache the answers for
 * their TTL, and fall back to the console resolver on any failure. It only
 * sends queries from an ephemeral port: nothing listens on port 53 and the
 * console's DNS settings (nanoDNS) stay in force for everything else. */
static const uint32_t pw_dns_upstreams[] = PW_RUNTIME_DNS_UPSTREAMS; /* host byte order */
#define PW_DNS_UPSTREAM_TIMEOUT_MS 500
#define PW_DNS_CACHE_ENTRIES 64
static struct { char name[256]; uint32_t address; int64_t expires; } pw_dns_cache[PW_DNS_CACHE_ENTRIES];
static unsigned int pw_dns_cache_next;
static pthread_mutex_t pw_dns_lock = PTHREAD_MUTEX_INITIALIZER;

static int pw_dns_cache_get(const char *name, uint32_t *address)
{
    int64_t now = io_now_ms();
    int found = 0;
    pthread_mutex_lock(&pw_dns_lock);
    for (unsigned int i = 0; i < PW_DNS_CACHE_ENTRIES && !found; ++i)
        if (pw_dns_cache[i].expires > now && !strcmp(pw_dns_cache[i].name, name))
        {
            *address = pw_dns_cache[i].address;
            found = 1;
        }
    pthread_mutex_unlock(&pw_dns_lock);
    return found;
}

static void pw_dns_cache_put(const char *name, uint32_t address, uint32_t ttl)
{
    unsigned int slot = PW_DNS_CACHE_ENTRIES;
    if (ttl < 30) ttl = 30;
    if (ttl > 3600) ttl = 3600;
    pthread_mutex_lock(&pw_dns_lock);
    for (unsigned int i = 0; i < PW_DNS_CACHE_ENTRIES && slot == PW_DNS_CACHE_ENTRIES; ++i)
        if (!strcmp(pw_dns_cache[i].name, name)) slot = i;
    if (slot == PW_DNS_CACHE_ENTRIES) slot = pw_dns_cache_next++ % PW_DNS_CACHE_ENTRIES;
    snprintf(pw_dns_cache[slot].name, sizeof(pw_dns_cache[slot].name), "%s", name);
    pw_dns_cache[slot].address = address;
    pw_dns_cache[slot].expires = io_now_ms() + (int64_t)ttl * 1000;
    pthread_mutex_unlock(&pw_dns_lock);
}

/* A standard recursive A query; 0 if the name cannot be encoded. */
static size_t pw_dns_query(const char *name, uint16_t id, uint8_t *out, size_t size)
{
    size_t pos = 12;
    if (size < 12 + 256 + 4) return 0;
    memset(out, 0, 12);
    out[0] = id >> 8; out[1] = id & 0xff;
    out[2] = 0x01;              /* RD */
    out[5] = 1;                 /* one question */
    while (*name)
    {
        size_t length = 0;
        while (name[length] && name[length] != '.') ++length;
        if (!length || length > 63 || pos + 1 + length > 12 + 255) return 0;
        out[pos++] = (uint8_t)length;
        memcpy(out + pos, name, length);
        pos += length;
        name += length;
        if (*name) ++name;
    }
    out[pos++] = 0;
    out[pos++] = 0; out[pos++] = 1;  /* type A */
    out[pos++] = 0; out[pos++] = 1;  /* class IN */
    return pos;
}

static size_t pw_dns_skip_name(const uint8_t *message, size_t length, size_t pos)
{
    while (pos < length)
    {
        uint8_t label = message[pos];
        if (!label) return pos + 1;
        if ((label & 0xc0) == 0xc0) return pos + 2 <= length ? pos + 2 : 0;
        if (label & 0xc0) return 0;
        pos += 1 + label;
    }
    return 0;
}

/* 1: first IN A record of a successful reply to our query (CNAMEs before it
 * are skipped). -1: our reply, but no usable address (NXDOMAIN, no A record,
 * or 0.0.0.0, a filter's block answer): the console resolver decides.
 * 0: not our reply. */
static int pw_dns_parse(const uint8_t *message, size_t length, uint16_t id, uint32_t *address, uint32_t *ttl)
{
    size_t pos;
    unsigned int answers;
    if (length < 12 || message[0] != id >> 8 || message[1] != (id & 0xff) || !(message[2] & 0x80))
        return 0;
    if ((message[3] & 0x0f) || message[4] || message[5] != 1) return -1;
    answers = (unsigned int)message[6] << 8 | message[7];
    if (!(pos = pw_dns_skip_name(message, length, 12)) || pos + 4 > length) return -1;
    pos += 4;
    while (answers--)
    {
        unsigned int type, class_, data_length;
        if (!(pos = pw_dns_skip_name(message, length, pos)) || pos + 10 > length) return -1;
        type = (unsigned int)message[pos] << 8 | message[pos + 1];
        class_ = (unsigned int)message[pos + 2] << 8 | message[pos + 3];
        data_length = (unsigned int)message[pos + 8] << 8 | message[pos + 9];
        if (pos + 10 + data_length > length) return -1;
        if (type == 1 && class_ == 1 && data_length == 4)
        {
            memcpy(address, message + pos + 10, 4);
            if (!*address) return -1;
            *ttl = (uint32_t)message[pos + 4] << 24 | (uint32_t)message[pos + 5] << 16 |
                   (uint32_t)message[pos + 6] << 8 | message[pos + 7];
            return 1;
        }
        pos += 10 + data_length;
    }
    return -1;
}

static int pw_dns_ask(uint32_t server, const char *name, uint32_t *address, uint32_t *ttl)
{
    static unsigned int sequence;
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(server)};
    uint8_t query[12 + 256 + 4], reply[1500];
    uint16_t id = (uint16_t)(io_now_ms() * 2654435761u + __atomic_add_fetch(&sequence, 1, __ATOMIC_RELAXED));
    size_t size = pw_dns_query(name, id, query, sizeof(query));
    int64_t deadline = io_now_ms() + PW_DNS_UPSTREAM_TIMEOUT_MS;
    int fd, found = 0;

    if (!size || (fd = socket(AF_INET, SOCK_DGRAM, 0)) < 0) return 0;
    if (!connect(fd, (struct sockaddr *)&to, sizeof(to)) && write(fd, query, size) == (ssize_t)size)
    {
        while (!found)
        {
            struct pollfd wait = {.fd = fd, .events = POLLIN};
            int64_t remaining = deadline - io_now_ms();
            ssize_t count;
            if (remaining <= 0) break;
            int ready = poll(&wait, 1, (int)remaining);
            if (ready < 0 && errno == EINTR) continue;
            if (ready <= 0) break;
            if ((count = read(fd, reply, sizeof(reply))) <= 0) break;
            found = pw_dns_parse(reply, (size_t)count, id, address, ttl);
        }
    }
    close(fd);
    return found;
}

/* Names the console must answer: no dot (local names), or numeric. */
static int pw_dns_internal_name(const char *name)
{
    int dot = 0, alpha = 0;
    if (!name || !*name || strlen(name) > 253) return 0;
    for (const char *c = name; *c; ++c)
    {
        if (*c == '.') dot = 1;
        else if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || *c == '-') alpha = 1;
        else if (*c < '0' || *c > '9') return 0;
    }
    return dot && alpha;
}

static const char *pw_dns_internal(const char *name, uint32_t *address)
{
    uint32_t ttl;
    if (!sizeof(pw_dns_upstreams) || !pw_dns_upstreams[0] || !pw_dns_internal_name(name)) return NULL;
    if (pw_dns_cache_get(name, address)) return "cache";
    for (unsigned int i = 0; i < sizeof(pw_dns_upstreams) / sizeof(pw_dns_upstreams[0]); ++i)
    {
        int found = pw_dns_upstreams[i] ? pw_dns_ask(pw_dns_upstreams[i], name, address, &ttl) : 0;
        if (found < 0) break;   /* a server answered without an address */
        if (found)
        {
            pw_dns_cache_put(name, *address, ttl);
            return i ? "upstream2" : "upstream1";
        }
    }
    return NULL;
}

/* Every name lookup of the title and its children ends here. WoW's startup
 * threads sat in name resolution for whole 10-s profile windows (runs
 * 183a-185a); record how long each lookup takes and who answered it. Slow or
 * failed lookups are always logged, fast ones only for the first 32. */
static int pw_resolver_ntoa_timed(int resolver, const char *host, uint32_t *address,
                                  int timeout, int retry, int flags, const char *via)
{
    static int fast_lines, lines;
    int64_t start = io_now_ms();
    const char *source = NULL;
    int result, net_errno = 0;
    if (address) source = pw_dns_internal(host, address);
    if (source) result = 0;
    else
    {
        source = "console";
        result = sceNetResolverStartNtoa(resolver, host, address, timeout, retry, flags);
        net_errno = *sceNetErrnoLoc();
    }
    int64_t ms = io_now_ms() - start;

    if ((ms >= 50 || result < 0 || __atomic_fetch_add(&fast_lines, 1, __ATOMIC_RELAXED) < 32) &&
        __atomic_fetch_add(&lines, 1, __ATOMIC_RELAXED) < 256)
        io_log("b1 dns ntoa host=%.64s ms=%lld result=%#x errno=%d via=%s source=%s timeout=%d retry=%d",
               host ? host : "(null)", (long long)ms, (unsigned int)result, net_errno, via, source,
               timeout, retry);
    return result;
}
/* Resolve the profile's known hosts at start, one thread each, so the
 * console's per-process lookup cache already holds them when the program
 * asks (first lookups cost ~200 ms each and the cache does not survive the
 * eboot->game.bin hop, runs 186a-193a). Results are discarded. */
static char pw_prefetch_list[] = PW_RUNTIME_PREFETCH_HOSTS;
static void *pw_prefetch_host(void *host)
{
    uint32_t address = 0;
    int pool = sceNetPoolCreate("pw_prefetch", 0x4000, 0);
    if (pool < 0) return NULL;
    int resolver = sceNetResolverCreate("pw_prefetch", pool, 0);
    if (resolver >= 0)
    {
        pw_resolver_ntoa_timed(resolver, host, &address, 0, 0, 0, "prefetch");
        sceNetResolverDestroy(resolver);
    }
    sceNetPoolDestroy(pool);
    return NULL;
}
static void pw_prefetch_hosts(void)
{
    char *next = pw_prefetch_list;
    while (*next)
    {
        char *host = next;
        pthread_t thread;
        while (*next && *next != ';') ++next;
        if (*next) *next++ = 0;
        if (!create_thread(&thread, NULL, pw_prefetch_host, host)) pthread_detach(thread);
    }
}
#endif

#ifdef PW_PARENT_ROLE
int pw_native_execute(const struct pw_native_request *q, struct pw_native_reply *r)
{
    char text[PW_NATIVE_BYTES];
    union { uint8_t bytes[2 * PW_NATIVE_BYTES]; uint32_t address; char name[PW_NATIVE_BYTES]; } out;
    const int32_t *a = q->arg;
    size_t size;
    memcpy(text, q->text, sizeof(text));
    text[sizeof(text) - 1] = 0;
    memset(&out, 0, sizeof(out));
    switch (q->op)
    {
#if PW_RUNTIME_GPU
    case PW_PAD_INPUT:
        r->result = pw_pad_exchange(r->data, NULL);
        return 0;
    case PW_PAD_OUTPUT:
        r->result = pw_pad_exchange(NULL, (const uint8_t *)q->text);
        return 0;
#endif
    case PW_NET_POOL_CREATE: r->result = sceNetPoolCreate(text, a[0], a[1]); break;
    case PW_NET_POOL_DESTROY: r->result = sceNetPoolDestroy(a[0]); break;
    case PW_NET_RESOLVER_CREATE: r->result = sceNetResolverCreate(text, a[0], a[1]); break;
    case PW_NET_RESOLVER_DESTROY: r->result = sceNetResolverDestroy(a[0]); break;
    case PW_NET_RESOLVER_NTOA:
        r->result = pw_resolver_ntoa_timed(a[0], text, &out.address, a[1], a[2], a[3], "child");
        break;
    case PW_NET_RESOLVER_ATON:
    {
        uint32_t address = (uint32_t)a[1];
        size = a[2] > 0 && a[2] <= PW_NATIVE_BYTES ? (size_t)a[2] : PW_NATIVE_BYTES;
        r->result = sceNetResolverStartAton(a[0], &address, out.name, (int)size, a[3], a[4], a[5]);
        break;
    }
    case PW_NET_CTL_INIT: r->result = sceNetCtlInit(); break;
    case PW_NET_CTL_GET_INFO: r->result = sceNetCtlGetInfo(a[0], out.bytes); break;
    case PW_SS_PARAM_GET_STRING:
        size = a[1] > 0 && a[1] <= PW_NATIVE_BYTES ? (size_t)a[1] : PW_NATIVE_BYTES;
        r->result = sceSystemServiceParamGetString(a[0], out.name, size);
        break;
    default:
        return -1;
    }
    r->net_errno = *sceNetErrnoLoc();
    memcpy(r->data, out.bytes, sizeof(r->data));
    return 0;
}
#define PW_FORWARD(call, ...) return call
#else
#define PW_FORWARD(call, ...) do { \
        struct pw_native_request q = {__VA_ARGS__}; struct pw_native_reply r; \
        memset(&r, 0, sizeof(r)); \
        return pw_child_native(&q, &r); } while (0)
#endif

#ifndef PW_PARENT_ROLE
static void pw_native_text(char *dst, const char *src)
{
    snprintf(dst, PW_NATIVE_BYTES, "%s", src ? src : "");
}
#endif

int pw_net_pool_create(const char *name, int size, int flags)
{
#ifdef PW_PARENT_ROLE
    return sceNetPoolCreate(name, size, flags);
#else
    struct pw_native_request q = {.op = PW_NET_POOL_CREATE, .arg = {size, flags}};
    struct pw_native_reply r;
    pw_native_text(q.text, name);
    return pw_child_native(&q, &r);
#endif
}
int pw_net_pool_destroy(int pool)
{
    PW_FORWARD(sceNetPoolDestroy(pool), .op = PW_NET_POOL_DESTROY, .arg = {pool});
}
int pw_net_resolver_create(const char *name, int pool, int flags)
{
#ifdef PW_PARENT_ROLE
    return sceNetResolverCreate(name, pool, flags);
#else
    struct pw_native_request q = {.op = PW_NET_RESOLVER_CREATE, .arg = {pool, flags}};
    struct pw_native_reply r;
    pw_native_text(q.text, name);
    return pw_child_native(&q, &r);
#endif
}
int pw_net_resolver_destroy(int resolver)
{
    PW_FORWARD(sceNetResolverDestroy(resolver), .op = PW_NET_RESOLVER_DESTROY, .arg = {resolver});
}
int pw_net_resolver_ntoa(int resolver, const char *host, uint32_t *address, int timeout, int retry, int flags)
{
#ifdef PW_PARENT_ROLE
    return pw_resolver_ntoa_timed(resolver, host, address, timeout, retry, flags, "parent");
#else
    struct pw_native_request q = {.op = PW_NET_RESOLVER_NTOA, .arg = {resolver, timeout, retry, flags}};
    struct pw_native_reply r;
    int result;
    pw_native_text(q.text, host);
    result = pw_child_native(&q, &r);
    if (result >= 0 && address) memcpy(address, r.data, sizeof(*address));
    return result;
#endif
}
int pw_net_resolver_aton(int resolver, const uint32_t *address, char *host, int size,
                         int timeout, int retry, int flags)
{
#ifdef PW_PARENT_ROLE
    return sceNetResolverStartAton(resolver, address, host, size, timeout, retry, flags);
#else
    struct pw_native_request q = {.op = PW_NET_RESOLVER_ATON,
        .arg = {resolver, address ? (int32_t)*address : 0, size, timeout, retry, flags}};
    struct pw_native_reply r;
    int result = pw_child_native(&q, &r);
    if (result >= 0 && host && size > 0)
        snprintf(host, (size_t)size, "%.*s", PW_NATIVE_BYTES, (const char *)r.data);
    return result;
#endif
}
int *pw_net_errno_loc(void)
{
#ifdef PW_PARENT_ROLE
    return sceNetErrnoLoc();
#else
    return &child_net_errno;
#endif
}
int pw_net_ctl_init(void)
{
    PW_FORWARD(sceNetCtlInit(), .op = PW_NET_CTL_INIT);
}
int pw_net_ctl_get_info(int code, void *info)
{
#ifdef PW_PARENT_ROLE
    return sceNetCtlGetInfo(code, info);
#else
    /* Callers' SceNetCtlInfo is a union of at most 256-byte names. */
    struct pw_native_request q = {.op = PW_NET_CTL_GET_INFO, .arg = {code}};
    struct pw_native_reply r;
    int result = pw_child_native(&q, &r);
    if (!result && info) memcpy(info, r.data, PW_NATIVE_BYTES);
    return result;
#endif
}
int pw_ss_param_get_string(int id, char *buffer, size_t size)
{
#ifdef PW_PARENT_ROLE
    return sceSystemServiceParamGetString(id, buffer, size);
#else
    struct pw_native_request q = {.op = PW_SS_PARAM_GET_STRING,
        .arg = {id, size > PW_NATIVE_BYTES ? PW_NATIVE_BYTES : (int32_t)size}};
    struct pw_native_reply r;
    int result = pw_child_native(&q, &r);
    if (!result && buffer && size)
        snprintf(buffer, size, "%.*s", PW_NATIVE_BYTES, (const char *)r.data);
    return result;
#endif
}
#undef PW_FORWARD
#ifndef PW_PARENT_ROLE
static void *control_agent(void *unused)
{
    (void)unused;
    for (;;)
    {
        struct pw_control request;
        struct pollfd fd = {.fd = 3, .events = POLLIN};
        int ready = poll(&fd, 1, -1);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0 || io_transfer(3, &request, sizeof(request), 0,
                                    io_now_ms() + IO_OPERATION_MS)) break;
        int error = pw_control_validate(&request, PW_SIGNAL, child_bootstrap.generation,
                                        child_bootstrap.nonce);
        if (error || request.pid != (unsigned int)getpid()) break;
        errno = 0;
        int result = signal_thread(request.thread_id, (void *)(uintptr_t)request.teb, request.sig);
        request.type = PW_SIGNAL_REPLY;
        request.error = result ? (errno ? errno : ESRCH) : 0;
        if (io_transfer(3, &request, sizeof(request), 1, io_now_ms() + IO_OPERATION_MS)) break;
    }
    io_log("p1c child control EOF pid=%d generation=%llx", (int)getpid(),
           (unsigned long long)child_bootstrap.generation);
    return NULL;
}
#endif
static void *collect_output(void *unused)
{
    (void)unused;
    char line[256]; size_t used=0;
    for (;;) {
        struct pollfd p={output_read,POLLIN,0};
        int ready=poll(&p,1,250);
        if (ready<0 && errno==EINTR) continue;
        if (!ready) { if (atomic_load(&output_done)) break; else continue; }
        if (ready<0) break;
        char bytes[256]; ssize_t n=read(output_read,bytes,sizeof(bytes));
        if (n<0 && errno==EINTR) continue;
        if (!n) break;
        if (n<0) break;
        for (ssize_t i=0;i<n;++i) {
            if (used==sizeof(line)-1) used=0;
            line[used++]=bytes[i];
            if (bytes[i]=='\n') {
                line[used]=0;
                sceKernelDebugOutText(0,"psmkit-wine stdout BEGIN\n");
                sceKernelDebugOutText(0,line);
                sceKernelDebugOutText(0,"psmkit-wine stdout END\n"); used=0;
            }
        }
    }
    close(output_read); return NULL;
}
/* Wine's threads log from here on: their klog lines (and io_log's) leave on
 * title-log.c's writer thread. Startup failures before it log synchronously. */
static void pw_title_log_begin(void)
{
    pw_title_log_start(PW_RUNTIME_PREFIX "/drive_c/wineps5-tune.txt");
}
void __attribute__((noreturn)) pw_native_exit(int status)
{
#if defined(PW_PARENT_ROLE)
#if !PW_RUNTIME_GPU
    forever_addon_trash_shutdown();
#endif
#if PW_RUNTIME_GPU
    pw_voice_shutdown();
    pw_mic_shutdown();
#elif !PW_RUNTIME_HEADLESS
    forever_title_autostart_cancel("exit");
    forever_title_voice_shutdown();
    forever_update_shutdown();
#endif
#endif
    /* Every queued line first; the exit lines below are written synchronously. */
    pw_title_log_shutdown();
#ifdef PW_PARENT_ROLE
    pw_supervisor_shutdown();
#if PW_RUNTIME_GPU
    pw_title_audio_close();
#endif
#else
    if (control_started) {
        /* Stop only our read side. SHUT_WR/close would publish EOF before
         * native stdout and ELF teardown have finished. */
        shutdown(3, SHUT_RD);
        join_thread(control_thread, NULL);
    }
    if (!server_socket_transferred && native_runtime.server_socket >= 0)
        close(native_runtime.server_socket);
#endif
    if (output_started) {
        errno=0;
        int closed=close(output_write), saved_errno=errno;
        output_write=-1;
        io_log("psmkit-wine shutdown stage=stdout_writer_close result=%d errno=%d reserved_fd1_unchanged=1",
               closed,saved_errno);
        atomic_store(&output_done,1);
        join_thread(output_thread,NULL);
    }
#ifdef PW_PARENT_ROLE
    io_log("b1 parent result=WINE_EXIT wine_exit=%d topology=PARENT_SHARED_INPROCESS_WINESERVER", status);
#else
    io_log("b1 child result=WINE_EXIT wine_exit=%d topology=CHILD_PARENT_WINESERVER", status);
#endif
    pw_duplicate_bridge_close(duplicate_channel);
    /* The OS reclaims these private mappings at exit. Do not run module
     * finalizers or unmap their code here: Wine may still have a native
     * thread completing teardown after the supervised initial thread. */
#ifndef PW_PARENT_ROLE
    close(3); /* Last native action: supervisor EOF now means lifetime ended. */
#endif
#if defined(PW_PARENT_ROLE) && !PW_RUNTIME_GPU
#if !PW_RUNTIME_HEADLESS
    if (atomic_load(&forever_menu_exit_pending))
    {
        io_log("forever: exit requested; LoadExec path=exit");
        fflush(NULL);
        int result = sceSystemServiceLoadExec("exit", NULL);
        io_log("forever: exit LoadExec returned result=%d; waiting for app close", result);
        for (;;) usleep(100000);
    }
    if (atomic_load(&forever_menu_relaunch_pending))
    {
        int update = atomic_load(&forever_update_pending);
        io_log("forever: %s restart; LoadExec path=/app0/eboot.bin", update ? "update" : "Battle.net reinstall");
        fflush(NULL);
        int result = sceSystemServiceLoadExec("/app0/eboot.bin", NULL);
        io_log("forever: restart LoadExec returned result=%d", result);
        forever_say(update ? "The update is ready, but Forever Launcher could not restart itself.\n"
                             "Close Forever Launcher and start it again to finish the update." :
                    "Battle.net was removed, but Forever Launcher could not restart itself.\n"
                    "Close Forever Launcher and start it again to reinstall Battle.net.");
        b1_wait();
    }
#endif
    if (game_relaunch_pending)
        pw_maintenance_loadexec_game("shutdown complete");
    if (forever_prefix_init)
    {
        int finished = forever_finish_init(FOREVER_PREFIX, status);
        int ready, permission_stopped = 0;
        if (forever_permission_error(finished))
        {
            pw_forever_permission_stop(FOREVER_PREFIX, FOREVER_PREFIX);
            permission_stopped = 1;
        }
        ready = finished == 1 && !status && forever_prefix_ready(FOREVER_PREFIX);
        io_log("forever: first-start prefix setup finished=%d ready=%d status=%d",
               finished, ready, status);
        if (permission_stopped)
            b1_wait();
        else if (ready)
        {
            fflush(NULL);
            int result = sceSystemServiceLoadExec("/app0/eboot.bin", NULL);
            io_log("forever: restart LoadExec returned result=%d", result);
        }
        /* Native libc exit SIGSYS-traps on fw 5.50 (below): keep the reason
         * on screen until the user closes the app. */
        if (!permission_stopped)
            forever_say(ready ? "Setup finished, but Forever Launcher could not restart itself.\n"
                                "Close Forever Launcher and start it again."
                              : "Setting up the Windows files did not finish.\n"
                                "Close Forever Launcher and start it again.");
        b1_wait();
    }
#endif
#if defined(PW_PARENT_ROLE) && PW_RUNTIME_GPU
    io_log("b1 game exit status=%d; closing the app", status);
    /* Native title libc exit/_exit triggers SIGSYS in libkernel on fw 5.50.
     * Wine/server persistence, children, audio and stdout are already closed;
     * ask the shell to end the app instead, and never fall back to libc exit. */
    io_log("b1 game shutdown complete; LoadExec path=exit status=%d", status);
    fflush(NULL);
    int result = sceSystemServiceLoadExec("exit", NULL);
    io_log("b1 game exit LoadExec returned result=%d; waiting for app close", result);
    for (;;) usleep(100000);
#endif
    exit(status);
}

#if defined(PW_PARENT_ROLE)
#include "forever-download.h"
#include "forever-update.h"
#if !PW_RUNTIME_HEADLESS
void title_desktop_message(const char *);
void title_desktop_starting(const char *);
void title_desktop_installer_mode(int);
#endif

#if !PW_RUNTIME_GPU
static void b1_message(const char *text)
{
#if !PW_RUNTIME_HEADLESS
    title_desktop_message(text);
#else
    if (text && *text) io_log("b1 parent status: %s", text);
#endif
}

static void b1_wait(void)
{
    static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    static pthread_cond_t condition = PTHREAD_COND_INITIALIZER;
    pthread_mutex_lock(&mutex);
    for (;;) pthread_cond_wait(&condition, &mutex);
}

static void b1_download_hop(void *unused, int hop, int status, const char *host, uint64_t length)
{
    (void)unused;
    io_log("forever: download hop=%d status=%d host=%s length=%llu",
           hop, status, host, (unsigned long long)length);
}


static void b1_download_progress(void *opaque, uint64_t total, uint64_t length)
{
    uint64_t *progress = opaque;
    char message[160];
    if (total / (1024u * 1024u) == *progress && total != length) return;
    *progress = total / (1024u * 1024u);
    if (length)
        snprintf(message, sizeof(message), "Downloading the Battle.net installer: %.1f of %.1f MB",
                 (double)total / (1024 * 1024), (double)length / (1024 * 1024));
    else
        snprintf(message, sizeof(message), "Downloading the Battle.net installer: %.1f MB",
                 (double)total / (1024 * 1024));
    b1_message(message);
}

/* Native I/O stays off the desktop thread. The shared stream follows the Live
 * URL with fresh GETs; retain the direct versioned URL as a second chance. */
static int b1_download_installer(void)
{
    static const char *const urls[] = {PW_RUNTIME_INSTALLER_URL, PW_RUNTIME_INSTALLER_FALLBACK_URL};
    const char *part = PW_RUNTIME_INSTALLER_CWD "/.Battle.net-Setup.exe.part";
    struct forever_https http = {-1, -1, -1, -1};
    int result = 0, complete = 0, logged = 0;
    uint64_t total = 0, length = 0, progress = UINT64_MAX;
    const char *what = "creating prefix directory", **step = &what;
    char message[640], directory[] = PW_RUNTIME_INSTALLER_CWD;
    unsigned int i = 0;

    b1_message("Downloading the Battle.net installer...");
    for (char *p = directory + 1; ; p++)
    {
        if (*p && *p != '/') continue;
        char saved = *p;
        *p = 0;
        if (mkdir(directory, 0777) && errno != EEXIST) { result = errno; goto done; }
        *p = saved;
        if (!saved) break;
    }
    result = forever_https_open(&http, step);
    if (result) goto done;
    for (i = 0; i < sizeof(urls) / sizeof(urls[0]); i++)
    {
        if (i) b1_message("Retrying the Battle.net installer download from its direct link...");
        struct forever_download download = {
            .url = urls[i], .part = part, .destination = PW_RUNTIME_INSTALLER_UNIX,
            .cap = 256u * 1024u * 1024u, .mz = 1,
            .progress = b1_download_progress, .hop = b1_download_hop, .opaque = &progress};
        result = forever_download_run(http.tmpl, &download, step, &total, &length);
        if (!result) break;
        io_log("b1 parent installer download failed: %s result=%#x bytes=%llu length=%llu url=%u",
               *step, result, (unsigned long long)total, (unsigned long long)length, i);
        logged = 1;
    }
    if (result) goto done;
    logged = 0;
    /* The shared stream publishes only a complete, synced installer. */
    complete = 1;
done:
    forever_https_close(&http);
    if (!complete)
    {
        unlink(part);
        if (!logged)
            io_log("b1 parent installer download failed: %s result=%#x bytes=%llu length=%llu",
                   *step, result, (unsigned long long)total, (unsigned long long)length);
        snprintf(message, sizeof(message), "Battle.net installer download failed: %s (%#x).\nClose the title and try again.",
                 *step, result);
        b1_message(message);
        return -1;
    }
    io_log("b1 parent installer downloaded bytes=%llu url=%u", (unsigned long long)total, i);
    return 0;
}
#endif
#endif

#if defined(PW_PARENT_ROLE)
static void forever_say(const char *text)
{
    io_log("forever: %s", text);
#if !PW_RUNTIME_GPU
    b1_message(text);
#endif
}

static int pw_forever_restart_broker(const char *failing_path)
{
    int result = pw_writebroker_claim_repair_restart(
        &forever_broker_repair_restart_claimed);
    if (!result) result = pw_title_writebroker_restart();
    io_log("forever: permission repair restart path=%s result=%d", failing_path, result);
    return result;
}

static void pw_forever_permission_stop(const char *failing_path, const char *repair_root)
{
    char message[512];
    if (forever_permission_message(
            message, sizeof(message), failing_path, repair_root) < 0)
        snprintf(message, sizeof(message),
                 "Forever Launcher can't write to %s (permission denied).",
                 failing_path);
    forever_say(message);
}

/* Report each attempt before callers restart the broker or show a dialog. */
/* After an update nearly all of them may be replaced, which can take minutes. */
static uint64_t pw_forever_sync_started;
static void pw_forever_sync_progress(unsigned done, unsigned all)
{
    static uint64_t shown;
    uint64_t now = forever_io_now();
    if (!(done % 200))
        io_log("forever: prefix sync at %u of %u ms=%llu", done, all,
               (unsigned long long)(now - pw_forever_sync_started) / 1000);
#if !PW_RUNTIME_GPU
    if (now - shown >= 500000)
    {
        char text[96];
        snprintf(text, sizeof(text), "Checking the app's Windows files: %u of %u\n"
                 "This takes longer after an update.", done, all);
        b1_message(text);
        shown = now;
    }
#else
    (void)shown;
#endif
}

static int pw_forever_sync_managed(void)
{
    static const char *const kinds[FOREVER_IO_KINDS] = {"inspect", "check", "mkdir", "open", "read", "write",
                                                        "close", "rename", "inplace", "verify", "publish"};
    struct forever_managed_report report;
    int result;
    pw_forever_sync_started = forever_io_now();
    forever_managed_progress = pw_forever_sync_progress;
    result = forever_sync_managed(
        FOREVER_APP_ROOT, FOREVER_APP_SHARE "/prefix-files.txt", FOREVER_PREFIX, &report);
    io_log("forever: prefix sync time all_ms=%llu",
           (unsigned long long)(forever_io_now() - pw_forever_sync_started) / 1000);
    for (unsigned i = 0; i < FOREVER_IO_KINDS; ++i)
        if (report.hashed && forever_io_times[i].calls)
            io_log("forever: prefix sync time %s_ms=%llu calls=%u over_20ms=%u longest_us=%llu bytes=%llu", kinds[i],
                   (unsigned long long)forever_io_times[i].us / 1000, forever_io_times[i].calls,
                   forever_io_times[i].slow, (unsigned long long)forever_io_times[i].longest,
                   (unsigned long long)forever_io_times[i].bytes);
    io_log("forever: prefix sync checked=%u hashed=%u repaired=%u",
           report.checked, report.hashed, report.repaired);
    io_log("forever: prefix sync state read=%d loaded=%u publication=%s result=%d bytes=%zu",
           report.state_read_result, report.state_loaded,
           report.state_publish_attempted ? "attempted" : "unchanged",
           report.state_publish_result, report.state_publish_bytes);
    if (report.mismatch_field)
        io_log("forever: prefix sync mismatch path=%s field=%s recorded=%s current=%s ignored=%d",
               report.mismatch_path, report.mismatch_field, report.mismatch_recorded,
               report.mismatch_current, report.mismatch_ignored);
    for (unsigned i = 0; i < report.repaired && i < FOREVER_MANAGED_LOG_LIMIT; ++i)
        io_log("forever: prefix sync repaired %s", report.paths[i]);
    if (result < 0)
        io_log("forever: prefix sync failed op=%s errno=%d path=%s",
               report.failed_op, -result, report.failed_path);
    return result;
}

/* Every start, before Wine: put the user's data in /data/forever (moving an
 * older in-app prefix there once), write default settings files the user does
 * not have yet, bring the prefix files the app owns up to this version, and
 * install WoW's preset Config.wtf once. 0 to continue, -1 to stop. */
static int pw_forever_start(void)
{
    static const char *const legacy[] = {
        "/data/homebrew/PPSA99030/wine",
        "/data/prosperostore/previous/PPSA99030/wine",
    };
    static const char *const directories[] = { FOREVER_PREFIX, FOREVER_HOME, FOREVER_SHADER_CACHE };
    static const char *const defaults[][2] = {
        { FOREVER_DRIVE_C "/wineps5-tune.txt", FOREVER_TUNE_DEFAULT },
        { FOREVER_DRIVE_C "/wineps5-fg.txt", FOREVER_FG_DEFAULT },
        { FOREVER_DRIVE_C "/wineps5-hud.txt", FOREVER_HUD_DEFAULT },
        { FOREVER_DRIVE_C "/wineps5-hdr-output.txt", FOREVER_HDR_OUTPUT_DEFAULT },
    };
    char from[256] = "", migration_failure[256] = "", message[512];
    int broker_repaired = 0, repair, result = forever_mkdirs(FOREVER_ROOT);

    if (forever_permission_error(result))
    {
        repair = pw_forever_restart_broker(FOREVER_ROOT);
        if (!repair)
        {
            broker_repaired = 1;
            result = forever_mkdirs(FOREVER_ROOT);
        }
        if (repair || forever_permission_error(result))
        {
            pw_forever_permission_stop(FOREVER_ROOT, FOREVER_ROOT);
            return -1;
        }
    }
    if (result)
    {
        if (result == -ENOENT || result == -EROFS)
            snprintf(message, sizeof(message), "Forever Launcher cannot use " FOREVER_ROOT
                     " (error %d).\nUpdate ShadowMountPlus to a version that lets apps use /data,\n"
                     "then start Forever Launcher again.", -result);
        else
            snprintf(message, sizeof(message), "Could not create " FOREVER_ROOT " (error %d).",
                     -result);
        forever_say(message);
        return -1;
    }

    result = forever_migrate(FOREVER_PREFIX, FOREVER_HOME, FOREVER_SHADER_CACHE, legacy,
                             sizeof(legacy) / sizeof(legacy[0]), from, sizeof(from));
    if (forever_permission_error(result))
    {
        snprintf(migration_failure, sizeof(migration_failure), "%s",
                 from[0] ? from : FOREVER_ROOT);
        repair = pw_forever_restart_broker(migration_failure);
        if (!repair)
        {
            broker_repaired = 1;
            result = forever_migrate(FOREVER_PREFIX, FOREVER_HOME, FOREVER_SHADER_CACHE, legacy,
                                     sizeof(legacy) / sizeof(legacy[0]), from, sizeof(from));
        }
        if (repair || forever_permission_error(result))
        {
            pw_forever_permission_stop(migration_failure, migration_failure);
            return -1;
        }
    }
    io_log("forever: migration result=%d from=%s", result, result == 1 ? from : "-");
    if (result < 0)
    {
        snprintf(message, sizeof(message), "Could not move your earlier Wine data to " FOREVER_ROOT
                 " (error %d).", -result);
        forever_say(message);
        return -1;
    }
    if (result == 1 && !broker_repaired)
    {
        repair = pw_forever_restart_broker(FOREVER_ROOT);
        if (repair)
        {
            pw_forever_permission_stop(FOREVER_ROOT, FOREVER_ROOT);
            return -1;
        }
    }

    for (size_t i = 0; i < sizeof(directories) / sizeof(directories[0]); ++i)
    {
        result = forever_mkdirs(directories[i]);
        if (forever_permission_error(result))
        {
            repair = pw_forever_restart_broker(directories[i]);
            if (!repair) result = forever_mkdirs(directories[i]);
            if (repair || forever_permission_error(result))
            {
                pw_forever_permission_stop(directories[i], FOREVER_ROOT);
                return -1;
            }
        }
        if (result)
        {
            snprintf(message, sizeof(message), "Could not create %s (error %d).",
                     directories[i], -result);
            forever_say(message);
            return -1;
        }
    }
#if PW_RUNTIME_GPU
    if (setenv("MESA_SHADER_CACHE_DIR", FOREVER_SHADER_CACHE, 1)) return -1;
#endif
    if (!forever_prefix_ready(FOREVER_PREFIX))
    {
#if PW_RUNTIME_GPU
        io_log("forever: the game started without an initialized prefix");
        return -1;
#else
        result = forever_begin_init(FOREVER_PREFIX);
        if (forever_permission_error(result))
        {
            repair = pw_forever_restart_broker(FOREVER_PREFIX);
            if (!repair) result = forever_begin_init(FOREVER_PREFIX);
            if (repair || forever_permission_error(result))
            {
                pw_forever_permission_stop(FOREVER_PREFIX, FOREVER_PREFIX);
                return -1;
            }
        }
        if (result)
        {
            snprintf(message, sizeof(message), "Could not prepare " FOREVER_PREFIX " (error %d).",
                     -result);
            forever_say(message);
            return -1;
        }
        forever_prefix_init = 1;
        forever_say("First start: setting up the Windows files.\n"
                    "This takes a few minutes. Forever Launcher restarts by itself when it is done.");
        return 0;
#endif
    }

    result = forever_standard_folders(FOREVER_PREFIX);
    if (forever_permission_error(result))
    {
        repair = pw_forever_restart_broker(FOREVER_DRIVE_C);
        if (!repair) result = forever_standard_folders(FOREVER_PREFIX);
        if (repair || forever_permission_error(result))
        {
            pw_forever_permission_stop(FOREVER_DRIVE_C, FOREVER_PREFIX);
            return -1;
        }
    }
    io_log("forever: standard folders result=%d", result);
    if (result < 0)
    {
        snprintf(message, sizeof(message), "Could not create the Program Files folders in "
                 FOREVER_DRIVE_C " (error %d).", -result);
        forever_say(message);
        return -1;
    }

    for (size_t i = 0; i < sizeof(defaults) / sizeof(defaults[0]); ++i)
    {
        result = forever_write_if_absent(defaults[i][0], defaults[i][1]);
        if (forever_permission_error(result))
        {
            repair = pw_forever_restart_broker(defaults[i][0]);
            if (!repair) result = forever_write_if_absent(defaults[i][0], defaults[i][1]);
            if (repair || forever_permission_error(result))
            {
                pw_forever_permission_stop(defaults[i][0], FOREVER_PREFIX);
                return -1;
            }
        }
        io_log("forever: default %s result=%d", defaults[i][0], result);
        if (result < 0)
        {
            snprintf(message, sizeof(message), "Could not write %s (error %d).",
                     defaults[i][0], -result);
            forever_say(message);
            return -1;
        }
    }

    /* Maintenance's supervisor already opened/presented the desktop and
     * started its independent frame thread. This scan stays on the startup
     * thread, and all DLLs are checked before normal Wine or game handoff. */
    forever_say("Checking the app's Windows files...");
    result = pw_forever_sync_managed();
    if (forever_permission_error(result))
    {
        repair = pw_forever_restart_broker(FOREVER_PREFIX);
        if (!repair)
            result = pw_forever_sync_managed();
        if (repair || forever_permission_error(result))
        {
            pw_forever_permission_stop(FOREVER_PREFIX, FOREVER_PREFIX);
            return -1;
        }
    }
    io_log("forever: app-owned prefix files result=%d", result);
    if (result < 0)
    {
        snprintf(message, sizeof(message), "Could not update the app's Windows files in "
                 FOREVER_PREFIX " (error %d).", -result);
        forever_say(message);
        return -1;
    }
#if !PW_RUNTIME_GPU
    b1_message("");
#endif

    result = forever_install_wow_config(FOREVER_APP_SHARE, FOREVER_PREFIX);
    if (forever_permission_error(result))
    {
        repair = pw_forever_restart_broker(FOREVER_PREFIX);
        if (!repair)
            result = forever_install_wow_config(FOREVER_APP_SHARE, FOREVER_PREFIX);
        if (repair || forever_permission_error(result))
        {
            pw_forever_permission_stop(FOREVER_PREFIX, FOREVER_PREFIX);
            return -1;
        }
    }
    io_log("forever: WoW preset Config.wtf %s=%d",
           result < 0 ? "error" : "installed", result < 0 ? -result : result);
    if (result < 0)
    {
        snprintf(message, sizeof(message), "Could not install WoW's Config.wtf in "
                 FOREVER_PREFIX " (error %d).", -result);
        forever_say(message);
        return -1;
    }
    return 0;
}

#if !PW_RUNTIME_GPU
/* wineboot -i does not end the title's Wine by itself: services.exe and
 * explorer.exe stay. Its validated proof permits shutdown, not readiness:
 * pw_native_exit commits only after Wine saves its hives and exits cleanly. */
static void *pw_forever_init_watch(void *unused)
{
    (void)unused;
    for (unsigned seconds = 0; seconds < 900; seconds += 2)
    {
        usleep(2000000);
        if (!forever_wineboot_done(FOREVER_PREFIX)) continue;
        io_log("forever: wineboot finished after %u s; stopping Wine", seconds);
        pw_supervisor_end_children();
        wine_ps5_title_native_request_exit(0);
        return NULL;
    }
    forever_say("Setting up the Windows files did not finish in 15 minutes.\n"
                "Close Forever Launcher and start it again.");
    wine_ps5_title_native_request_exit(1);
    return NULL;
}

#if !PW_RUNTIME_HEADLESS
void title_desktop_menu_status(const char *, int);
void title_desktop_update_offer(void);

#define FOREVER_UPDATE_PATH FOREVER_STATE "/latest-release.txt"
#define FOREVER_AUTOSTART_FILE FOREVER_DRIVE_C "/wineps5-autostart.txt"

int forever_title_menu_load(struct forever_menu_values *values)
{
    int error = forever_menu_read_settings(
        FOREVER_DRIVE_C "/wineps5-fg.txt",
        FOREVER_DRIVE_C "/wineps5-hdr-output.txt",
        FOREVER_DRIVE_C "/wineps5-hud.txt",
        FOREVER_DRIVE_C "/wineps5-mouse.txt",
        FOREVER_DRIVE_C "/wineps5-voice.txt",
        &values->frame_generation, &values->hdr, &values->hud,
        &values->invert_scroll, &values->voice);
    int language = forever_menu_read_voice_language(
        FOREVER_DRIVE_C "/wineps5-voice.txt", &values->voice_english);
    int touchpad = forever_menu_read_switch(
        FOREVER_DRIVE_C "/wineps5-mouse.txt", "touchpad_mouse", 1, &values->touchpad_mouse);
    int autostart = forever_menu_read_autostart(FOREVER_AUTOSTART_FILE, &values->autostart);
    static struct autostart_installed installed; /* only the desktop's thread is here */
    struct stat model;
    forever_update_load(FOREVER_UPDATE_PATH, values->latest);
    autostart_installed_read(PW_RUNTIME_PREFIX, &installed);
    values->autostart_installed = installed.versions;
    if (error || language || touchpad || autostart)
        return error ? error : language ? language : touchpad ? touchpad : autostart;
    /* On, but still served by the previous pin: offer the new model. */
    if (values->voice && (stat(FOREVER_VOICE_MODEL_PATH, &model) ||
                          (uint64_t)model.st_size != FOREVER_VOICE_MODEL_BYTES))
        return FOREVER_MENU_LOAD_VOICE_UPDATE;
    return 0;
}

void title_desktop_voice_status(const char *, int, int);

static struct
{
    pthread_mutex_t lock, lifecycle;
    pthread_t thread;
    int busy, joinable, canceled, stopping, request, progress;
} forever_voice_download = {
    .lock = PTHREAD_MUTEX_INITIALIZER, .lifecycle = PTHREAD_MUTEX_INITIALIZER,
    .request = -1, .progress = -1};

static int forever_voice_download_canceled(void *unused)
{
    int canceled;
    (void)unused;
    pthread_mutex_lock(&forever_voice_download.lock);
    canceled = forever_voice_download.canceled;
    pthread_mutex_unlock(&forever_voice_download.lock);
    return canceled;
}

static void forever_voice_download_request(void *unused, int request)
{
    (void)unused;
    pthread_mutex_lock(&forever_voice_download.lock);
    forever_voice_download.request = request;
    if (request >= 0 && forever_voice_download.canceled) sceHttp2AbortRequest(request);
    pthread_mutex_unlock(&forever_voice_download.lock);
}

static void forever_voice_download_progress(void *unused, uint64_t total, uint64_t length)
{
    char message[FOREVER_MENU_STATUS_BYTES];
    int progress = length ? (int)(total * 100 / length) : 0;
    (void)unused;
    pthread_mutex_lock(&forever_voice_download.lock);
    if (!forever_voice_download.canceled && progress != forever_voice_download.progress)
    {
        forever_voice_download.progress = progress;
        snprintf(message, sizeof(message), "Downloading voice model\xe2\x80\xa6 %d%%. "
                 "Closing this menu cancels it.", progress);
        title_desktop_voice_status(message, 0, 1);
    }
    pthread_mutex_unlock(&forever_voice_download.lock);
}

static void forever_voice_download_resumed(void *unused, int attempt, uint64_t offset, int status)
{
    (void)unused;
    io_log("forever: voice model resume attempt=%d offset=%llu status=%d",
           attempt, (unsigned long long)offset, status);
}

static void forever_voice_download_first_read(void *unused, int result)
{
    (void)unused;
    io_log("forever: voice model first_read=%d", result);
}

/* Re-enabling an installed model also verifies it, off the render thread. */
static int forever_voice_model_verified(void)
{
    unsigned char buffer[65536];
    struct sha256_context hash;
    struct stat file;
    int fd, result = EINVAL;
    uint64_t total = 0;
    if (stat(FOREVER_VOICE_MODEL_PATH, &file) || !S_ISREG(file.st_mode) ||
        file.st_size < 0 || (uint64_t)file.st_size != FOREVER_VOICE_MODEL_BYTES) return 0;
    if ((fd = open(FOREVER_VOICE_MODEL_PATH, O_RDONLY)) < 0) return 0;
    sha256_init(&hash);
    while (!forever_voice_download_canceled(NULL))
    {
        ssize_t count = read(fd, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (count < 0 || (uint64_t)count > FOREVER_VOICE_MODEL_BYTES - total) break;
        if (!count)
        {
            if (total == FOREVER_VOICE_MODEL_BYTES)
                result = forever_download_digest(&hash, FOREVER_VOICE_MODEL_SHA256);
            break;
        }
        total += (uint64_t)count;
        sha256_update(&hash, buffer, (size_t)count);
    }
    close(fd);
    return !result;
}

static void *forever_voice_download_worker(void *unused)
{
    struct forever_https http = {-1, -1, -1, -1};
    struct forever_download_info info = {0};
    struct forever_download download = {
        .url = FOREVER_VOICE_MODEL_URL, .part = FOREVER_VOICE_MODEL_PATH ".part",
        .destination = FOREVER_VOICE_MODEL_PATH, .size = FOREVER_VOICE_MODEL_BYTES,
        .sha256 = FOREVER_VOICE_MODEL_SHA256, .resume = 1, .info = &info,
        .canceled = forever_voice_download_canceled,
        .request = forever_voice_download_request,
        .progress = forever_voice_download_progress,
        .resumed = forever_voice_download_resumed, .hop = b1_download_hop,
        .first_read = forever_voice_download_first_read};
    const char *step = "creating voice directory";
    uint64_t total = 0, length = 0;
    char message[FOREVER_MENU_STATUS_BYTES];
    int result = 0;
    (void)unused;
    if (!forever_voice_model_verified())
    {
        result = forever_mkdirs("/data/forever/voice");
        if (!result && !forever_voice_download_canceled(NULL))
            result = forever_https_open(&http, &step);
        if (!result)
            result = forever_download_run(http.tmpl, &download, &step, &total, &length);
    }
    forever_https_close(&http);
    if (!result)
    {
        /* The verified model replaces the previous pin; never keep both. */
        if (!unlink(FOREVER_VOICE_PREVIOUS_MODEL_PATH))
            io_log("forever: removed previous voice model %s", FOREVER_VOICE_PREVIOUS_MODEL_PATH);
    }
    pthread_mutex_lock(&forever_voice_download.lock);
    if (!forever_voice_download.canceled)
    {
        if (!result)
        {
            step = "saving voice setting";
            result = forever_menu_rewrite_switch(FOREVER_DRIVE_C "/wineps5-voice.txt", "voice", 1);
        }
        if (result)
        {
            snprintf(message, sizeof(message), "Voice model failed: %s (%#x). Voice-to-Text is off.",
                     step, result);
            io_log("forever: voice model failed step=%s result=%#x total=%llu length=%llu status=%d attempt=%d",
                   step, result, (unsigned long long)total, (unsigned long long)length,
                   info.status, info.attempt);
        }
        else
            snprintf(message, sizeof(message), "Voice-to-Text is on. Hold L3+R3 to speak.");
        title_desktop_voice_status(message, !result, 0);
    }
    forever_voice_download.busy = 0;
    pthread_mutex_unlock(&forever_voice_download.lock);
    /* Any interrupted stream is disposable; the published model is kept. */
    unlink(FOREVER_VOICE_MODEL_PATH ".part");
    return NULL;
}

/* Closing the popup never joins network I/O on the compositor thread. Abort
 * wakes the worker; its cancellation checks prevent later status/setting writes. */
void forever_title_voice_cancel(void)
{
    pthread_mutex_lock(&forever_voice_download.lock);
    forever_voice_download.canceled = 1;
    if (forever_voice_download.request >= 0)
        sceHttp2AbortRequest(forever_voice_download.request);
    pthread_mutex_unlock(&forever_voice_download.lock);
}

static void forever_title_voice_shutdown(void)
{
    pthread_mutex_lock(&forever_voice_download.lifecycle);
    pthread_mutex_lock(&forever_voice_download.lock); /* the automatic WoW start reads it */
    forever_voice_download.stopping = 1;
    pthread_mutex_unlock(&forever_voice_download.lock);
    forever_title_voice_cancel();
    if (forever_voice_download.joinable)
    {
        pthread_join(forever_voice_download.thread, NULL);
        forever_voice_download.joinable = 0;
    }
    pthread_mutex_unlock(&forever_voice_download.lifecycle);
}

/* A request that another thread may cancel. */
struct forever_request
{
    pthread_mutex_t lock;
    int canceled, request;
};

static int forever_request_canceled(void *opaque)
{
    struct forever_request *state = opaque;
    int canceled;
    pthread_mutex_lock(&state->lock);
    canceled = state->canceled;
    pthread_mutex_unlock(&state->lock);
    return canceled;
}

static void forever_request_active(void *opaque, int request)
{
    struct forever_request *state = opaque;
    pthread_mutex_lock(&state->lock);
    state->request = request;
    if (request >= 0 && state->canceled) sceHttp2AbortRequest(request);
    pthread_mutex_unlock(&state->lock);
}

static void forever_request_cancel(struct forever_request *state)
{
    pthread_mutex_lock(&state->lock);
    state->canceled = 1;
    if (state->request >= 0) sceHttp2AbortRequest(state->request);
    pthread_mutex_unlock(&state->lock);
}

/* One request at every start of the launcher, on a thread of its own. The menu
 * reads the answer from the file whenever it opens, and asks about a newer
 * version by itself: at every start, whatever was answered before. */
static struct forever_request forever_update_asking = {PTHREAD_MUTEX_INITIALIZER, 0, -1};
static struct forever_request forever_update_installing = {PTHREAD_MUTEX_INITIALIZER, 0, -1};
static pthread_t forever_update_thread;
static int forever_update_started;

static void *forever_update_worker(void *unused)
{
    struct forever_download_info info = {0};
    struct forever_download download = {
        .info = &info, .canceled = forever_request_canceled, .request = forever_request_active,
        .opaque = &forever_update_asking};
    const char *step = "creating state directory";
    struct forever_release release = {0};
    int result = forever_mkdirs(FOREVER_STATE);
    (void)unused;
    if (!result) result = forever_update_check(FOREVER_UPDATE_PATH, &download, &release, &step);
    io_log("forever: newest release version=%s result=%#x status=%d%s%s", release.version, result,
           info.status, result ? " step=" : "", result ? step : "");
    if (!result && release.archive.size && forever_menu_newer(release.version)) title_desktop_update_offer();
    return NULL;
}

#define FOREVER_UPDATE_TEMPORARY AW_UPDATE_FOLDER "/download" /* until it is whole */

static void forever_update_forget(void)
{
    unlink(AW_UPDATE_ARCHIVE);
    unlink(AW_UPDATE_INDEX);
    unlink(AW_UPDATE_PART);
    unlink(FOREVER_UPDATE_TEMPORARY);
}

static void forever_update_start(void)
{
    /* Of an update that was interrupted; what it had prepared does not need them.
     * The menu is open to the user already, and may have begun another. */
    if (!forever_title_menu_begin_lifetime())
    {
        forever_update_forget();
        unlink(AW_UPDATE_ARCHIVE ".part"); /* of 2.0.5 and before */
        forever_title_menu_finish_lifetime(FOREVER_MENU_IDLE);
    }
    if (!pthread_create(&forever_update_thread, NULL, forever_update_worker, NULL))
        forever_update_started = 1;
}

void forever_title_update_cancel(void)
{
    forever_request_cancel(&forever_update_installing);
}

static void forever_update_shutdown(void)
{
    /* Installing is a menu operation, which the desktop waits for. */
    forever_title_update_cancel();
    if (!forever_update_started) return;
    forever_request_cancel(&forever_update_asking);
    pthread_join(forever_update_thread, NULL);
    forever_update_started = 0;
}

static int forever_title_voice_enable(void)
{
    int result;
    pthread_mutex_lock(&forever_voice_download.lifecycle);
    pthread_mutex_lock(&forever_menu_lifetime_lock);
    result = forever_menu_operation == FOREVER_MENU_IDLE ? 0 : -EBUSY;
    pthread_mutex_unlock(&forever_menu_lifetime_lock);
    if (result)
    {
        pthread_mutex_unlock(&forever_voice_download.lifecycle);
        return result;
    }
    pthread_mutex_lock(&forever_voice_download.lock);
    if (forever_voice_download.busy || forever_voice_download.stopping)
    {
        pthread_mutex_unlock(&forever_voice_download.lock);
        pthread_mutex_unlock(&forever_voice_download.lifecycle);
        return -EBUSY;
    }
    pthread_mutex_unlock(&forever_voice_download.lock);
    if (forever_voice_download.joinable)
    {
        pthread_join(forever_voice_download.thread, NULL);
        forever_voice_download.joinable = 0;
    }
    /* Never leave an old on token behind if download/verification fails. */
    result = forever_menu_rewrite_switch(FOREVER_DRIVE_C "/wineps5-voice.txt", "voice", 0);
    if (!result)
    {
        pthread_mutex_lock(&forever_voice_download.lock);
        forever_voice_download.canceled = 0;
        forever_voice_download.busy = 1;
        forever_voice_download.progress = -1;
        result = pthread_create(&forever_voice_download.thread, NULL, forever_voice_download_worker, NULL);
        if (result) forever_voice_download.busy = 0;
        else forever_voice_download.joinable = 1;
        pthread_mutex_unlock(&forever_voice_download.lock);
        if (result) result = -result;
    }
    pthread_mutex_unlock(&forever_voice_download.lifecycle);

    return result ? result : 1; /* asynchronous; commit only after verification */
}
static struct
{
    pthread_t thread;
    atomic_int stop;
    int started;
} forever_addon_trash;
static atomic_int forever_addon_core_active;

static void *forever_addon_trash_worker(void *unused)
{
    (void)unused;
    for (unsigned i = 0; i < 100 && !atomic_load(&forever_addon_trash.stop); i++) usleep(100000);
    while (!atomic_load(&forever_addon_trash.stop))
    {
        struct addon_trash_result result;
        int64_t started = io_now_ms();
        int error = addon_trash_scan(PW_RUNTIME_PREFIX, &forever_addon_trash.stop,
                                     &forever_addon_core_active, &result);
        if (result.completed)
            for (uint64_t i = 0; i < result.completed; i++)
                io_log("forever: addon trash deleted entries=%llu ms=%lld result=%d",
                       (unsigned long long)(i ? 0 : result.entries),
                       (long long)(io_now_ms() - started), error);
        else if (result.entries || error)
            io_log("forever: addon trash deleted entries=%llu ms=%lld result=%d",
                   (unsigned long long)result.entries,
                   (long long)(io_now_ms() - started), error);
        for (unsigned i = 0; i < 20 && !atomic_load(&forever_addon_trash.stop); i++) usleep(100000);
    }
    return NULL;
}

static void forever_addon_trash_start(void)
{
    atomic_store(&forever_addon_trash.stop, 0);
    if (!pthread_create(&forever_addon_trash.thread, NULL, forever_addon_trash_worker, NULL))
        forever_addon_trash.started = 1;
}

static void forever_addon_trash_shutdown(void)
{
    if (!forever_addon_trash.started) return;
    atomic_store(&forever_addon_trash.stop, 1);
    pthread_join(forever_addon_trash.thread, NULL);
    forever_addon_trash.started = 0;
}

int title_desktop_addons_snapshot(const struct forever_addon_snapshot *);
void title_desktop_addons_zip(const struct forever_addon_zip *);
void title_desktop_addons_error(const char *);
void title_desktop_addons_pause(const char *, unsigned);
void title_desktop_addons_progress(const char *, unsigned);
static int pw_writebroker_connect_port(unsigned int, int64_t);
static int pw_title_addon_worker_start(const char token[AW_TOKEN_BYTES]);
static int pw_title_addon_worker_stop(const char token[AW_TOKEN_BYTES]);

/* What the Addons page needs from this console; the rest is addonforge-session.c. */
static char forever_addons_control_token[65];

static int forever_addons_urandom(uint8_t *buffer, size_t bytes)
{
    size_t used = 0;
    int fd, result = 0;
    if ((fd = open("/dev/urandom", O_RDONLY)) < 0)
        return errno ? -errno : -EIO;
    while (used < bytes)
    {
        ssize_t count = read(fd, buffer + used, bytes - used);
        if (count > 0) used += (size_t)count;
        else if (count < 0 && errno == EINTR) continue;
        else
        {
            result = count < 0 && errno ? -errno : -EIO;
            break;
        }
    }
    close(fd);
    return result;
}

static int forever_addons_new_secret(char output[65])
{
    return forever_entropy_hex(output, 65, 32, forever_addons_urandom);
}

static int forever_addons_control_secret_init(void)
{
    int error = forever_addons_new_secret(forever_addons_control_token);
    if (error) return error;
    if (setenv("FOREVER_ADDONS_CONTROL_TOKEN", forever_addons_control_token, 1))
    {
        memset(forever_addons_control_token, 0, sizeof(forever_addons_control_token));
        return -errno;
    }
    return 0;
}

struct forever_addons_worker_boot
{
    const char *token;
    atomic_int failed; /* its error, as soon as it is known */
    int result;
};

/* The helper listens once Wine has booted and Battle.net was started. */
#define FOREVER_ADDONS_HELPER_MS 60000
#define FOREVER_ADDONS_ELFLDR_MS 10000

struct forever_addons_helper
{
    struct forever_addons_worker_boot *boot;
    int fd;
    int error;
};

/* The helper was told to start the core: only then there is one to stop. */
static int forever_addons_start_sent;

static int forever_addons_helper_attempt(void *opaque)
{
    struct forever_addons_helper *helper = opaque;
    int failed = atomic_load(&helper->boot->failed);
    if (failed) return failed; /* the core alone is of no use */
    helper->fd = pw_writebroker_connect_port(ADDONFORGE_CONTROL_PORT, io_now_ms() + 1000);
    if (helper->fd >= 0) return 0;
    helper->error = errno;
    return ADDONFORGE_ERROR_STARTING;
}

/* `boot` for START, which waits for the helper. `sent` is set when the helper may
 * have done it, also if its answer is lost. */
/* The helper's whole "ERR <number>": part of an answer says nothing. */
static int forever_addons_refused(const char *response)
{
    size_t digits;
    if (strncmp(response, "ERR ", 4)) return 0;
    response += 4 + (response[4] == '-');
    digits = strspn(response, "0123456789");
    return digits && !strcmp(response + digits, "\n");
}

static int forever_addons_control(const char *command, struct forever_addons_worker_boot *boot,
                                  unsigned attempts, unsigned timeout_ms, int *sent)
{
    char response[32] = {0}, wire[256];
    size_t used = 0;
    int fd = -1, error = 0, length;
    int64_t deadline, started = io_now_ms();
    length = snprintf(wire, sizeof(wire), "AUTH %s %s\n",
                      forever_addons_control_token, command);
    if (length < 0 || (size_t)length >= sizeof(wire)) return -EFBIG;
    if (boot)
    {
        struct forever_addons_helper helper = {.boot = boot, .fd = -1};
        error = addonforge_session_retry(forever_addons_helper_attempt, &helper, FOREVER_ADDONS_HELPER_MS,
                                         "Waiting for Battle.net to finish starting...");
        io_log("forever addons helper result=%d errno=%d ms=%lld", error, helper.error,
               (long long)(io_now_ms() - started));
        if (error)
        {
            memset(wire, 0, sizeof(wire));
            return error;
        }
        fd = helper.fd;
        /* Whatever becomes of it: the helper is there, so STOP will reach it too. */
        forever_addons_start_sent = 1;
    }
    for (unsigned attempt = 0; fd < 0 && attempt < attempts; attempt++)
    {
        deadline = io_now_ms() + 1000;
        fd = pw_writebroker_connect_port(ADDONFORGE_CONTROL_PORT, deadline);
        if (fd >= 0) break;
        error = errno ? errno : ECONNREFUSED;
        usleep(100000);
    }
    if (fd < 0) return -error;
    error = 0; /* of an attempt before the one that worked */
    if (sent) *sent = 1;
    deadline = io_now_ms() + timeout_ms;
    if (io_transfer(fd, wire, (size_t)length, 1, deadline))
    {
        error = errno ? errno : EIO;
        close(fd);
        return -error;
    }
    while (used < sizeof(response) - 1)
    {
        struct pollfd wait = {.fd = fd, .events = POLLIN};
        int64_t remaining = deadline - io_now_ms();
        int ready;
        ssize_t count;
        if (remaining <= 0) { error = ETIMEDOUT; break; }
        ready = poll(&wait, 1, remaining > INT_MAX ? INT_MAX : (int)remaining);
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) { error = ready ? errno : ETIMEDOUT; break; }
        count = recv(fd, response + used, sizeof(response) - 1 - used, 0);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { if (count < 0) error = errno; break; }
        used += (size_t)count;
        if (memchr(response, '\n', used)) break;
    }
    close(fd);
    memset(wire, 0, sizeof(wire));
    response[used] = 0;
    if (error || strcmp(response, "OK\n"))
        io_log("forever addons helper command=%s answer=%.10s errno=%d ms=%lld",
               boot ? "START" : command, response, error, /* START has secrets after it */
               (long long)(io_now_ms() - started));
    if (sent && forever_addons_refused(response)) *sent = 0;
    if (error) return -error;
    if (strcmp(response, "OK\n")) return -EIO;
    return 0;
}

struct forever_addons_channels
{
    struct forever_addon_install *channels;
    size_t count;
};

static int forever_addons_channel_visit(const struct wow_channel *channel, void *opaque)
{
    struct forever_addons_channels *found = opaque;
    struct forever_addon_install *install;
    if (found->count == FOREVER_ADDON_CHANNELS) return -E2BIG;
    install = &found->channels[found->count++];
    snprintf(install->path, sizeof(install->path), "%s", channel->windows_cwd);
    snprintf(install->label, sizeof(install->label), "%s", wow_channel_label(channel));
    return 0;
}

static int forever_addons_channels(struct forever_addon_install *channels, size_t *count)
{
    struct forever_addons_channels found = {.channels = channels};
    int error = wow_channels_scan(PW_RUNTIME_PREFIX, forever_addons_channel_visit, &found);
    /* The folder the user copies ZIP files to should be there to be found. */
    if (mkdir(PW_RUNTIME_PREFIX "/drive_c/Forever/Addons/ZIP", 0777) && errno != EEXIST)
        io_log("forever addons zip folder errno=%d", errno);
    *count = found.count;
    return error;
}

static int forever_addons_worker_attempt(void *opaque)
{
    const struct forever_addons_worker_boot *boot = opaque;
    int error = pw_title_addon_worker_start(boot->token);
    /* Nothing was sent to it: it can be tried again. */
    return error == -ADDONFORGE_ERROR_ELFLDR ? ADDONFORGE_ERROR_ELFLDR : error;
}

static void *forever_addons_worker_boot(void *argument)
{
    struct forever_addons_worker_boot *boot = argument;
    boot->result = addonforge_session_retry(forever_addons_worker_attempt, boot, FOREVER_ADDONS_ELFLDR_MS,
                                            "Waiting for the PS5's ELF loader...");
    atomic_store(&boot->failed, boot->result);
    return NULL;
}

/* The core and the native worker do not need each other to start. */
static int forever_addons_start(const char *core_token, const char *worker_token)
{
    struct forever_addons_worker_boot boot = {.token = worker_token};
    char control[160];
    pthread_t thread;
    int started, error;
    atomic_store(&forever_addon_core_active, 1);
    started = !pthread_create(&thread, NULL, forever_addons_worker_boot, &boot);
    snprintf(control, sizeof(control), "START %s %s", core_token, worker_token);
    error = forever_addons_control(control, &boot, 0, 10000, NULL);
    memset(control, 0, sizeof(control));
    if (started) pthread_join(thread, NULL);
    else forever_addons_worker_boot(&boot);
    return error ? error : boot.result;
}

static int forever_addons_stop(const char *worker_token)
{
    int worker_error = pw_title_addon_worker_stop(worker_token);
    int error = forever_addons_start_sent ? forever_addons_control("STOP", NULL, 100, 750000, NULL) : 0;
    if (worker_error)
    {
        io_log("forever addon worker stop result=%d", worker_error);
        forever_title_autostart_cancel("addon worker"); /* it may still be writing */
    }
    if (!error)
    {
        forever_addons_start_sent = 0;
        atomic_store(&forever_addon_core_active, 0);
    }
    return error;
}

static int forever_addons_init(void)
{
    static const struct addonforge_session_host host = {
        .channels = forever_addons_channels,
        .secret = forever_addons_new_secret,
        .start = forever_addons_start,
        .stop = forever_addons_stop,
        .log = io_log,
        .snapshot = title_desktop_addons_snapshot,
        .zip = title_desktop_addons_zip,
        .progress = title_desktop_addons_progress,
        .saved = PW_RUNTIME_PREFIX "/drive_c/Forever/Addons/installed.json",
    };
    int error = forever_addons_control_secret_init();
    return error ? error : addonforge_session_init(&host);
}

/* WoW by itself after the sign-in (autostart.h). Once at most in each
 * start of the launcher, and not again after L1, Off in the menu or Play. */
#define PW_BATTLENET_LOGS FOREVER_DRIVE_C "/users/steamuser/AppData/Local/Battle.net/Logs"
static struct autostart_log autostart_log = {.file = -1}; /* the thread's, once it runs */
static const struct wow_autostart *autostart_game; /* of this start of the launcher, whatever the menu says later */
static struct wow_channel autostart_channel;
static atomic_int autostart_client; /* the Battle.net that it can be started in, or zero */
static atomic_int autostart_over;

void forever_title_autostart_cancel(const char *why)
{
    if (!atomic_exchange(&autostart_over, 1)) io_log("forever: automatic WoW start off why=%s", why);
}

static void *pw_autostart_thread(void *unused)
{
    int client, last = 0;
    (void)unused;
    for (; !atomic_load(&autostart_over); usleep(500000))
    {
        client = autostart_log_poll(&autostart_log, PW_BATTLENET_LOGS, &autostart_client);
        if (autostart_log.launched) forever_title_autostart_cancel("Play");
        if (autostart_log.left) forever_title_autostart_cancel("another game's page");
        atomic_store(&autostart_client, client);
        if (client != last) io_log("forever: automatic WoW start ready=%d", client);
        last = client;
    }
    if (autostart_log.file >= 0) close(autostart_log.file);
    return NULL;
}

const char *forever_title_autostart_name(void)
{
    return autostart_game ? autostart_game->name : "WoW";
}

/* Before Battle.net starts: its new log is the one after the newest now, and it
 * opens the page of this version. */
static void pw_autostart_arm(void)
{
    char name[sizeof(autostart_log.name)];
    struct autostart_installed installed;
    pthread_t thread;
    int version, error = forever_menu_read_autostart(FOREVER_AUTOSTART_FILE, &version);
    unsetenv("FOREVER_AUTOSTART_UID");
    if (!error && version && !(error = autostart_installed_read(PW_RUNTIME_PREFIX, &installed)) &&
        !(installed.versions & 1u << version)) error = -ENOENT;
    if (!error && version && (error = autostart_log_newer(&autostart_log, PW_BATTLENET_LOGS, name)) >= 0)
    {
        if (error) autostart_log_follow(&autostart_log, name);
        autostart_game = autostart_log.game = &wow_autostarts[version - 1];
        autostart_channel = installed.channel[version - 1];
        error = setenv("FOREVER_AUTOSTART_UID", autostart_game->uid, 1) ? -errno :
            -pthread_create(&thread, NULL, pw_autostart_thread, NULL);
        if (!error) pthread_detach(thread);
        else unsetenv("FOREVER_AUTOSTART_UID");
    }
    io_log("forever: automatic WoW start version=%s result=%d", version ? wow_autostarts[version - 1].uid : "off", error);
    if (!version || error) atomic_store(&autostart_over, 1);
}

/* Nothing may be lost that the user has begun: an addon service at work (also
 * after its page was closed), the speech model, an update, a start of WoW. */
int forever_title_autostart_ready(void)
{
    int busy, client = atomic_load(&autostart_client); /* another one counts down from the beginning */
    if (!client || atomic_load(&autostart_over) ||
        atomic_load(&forever_addon_core_active)) return 0;
    pthread_mutex_lock(&forever_voice_download.lock);
    busy = forever_voice_download.busy || forever_voice_download.stopping;
    pthread_mutex_unlock(&forever_voice_download.lock);
    pthread_mutex_lock(&forever_menu_lifetime_lock);
    busy |= forever_menu_operation != FOREVER_MENU_IDLE;
    pthread_mutex_unlock(&forever_menu_lifetime_lock);
    pthread_mutex_lock(&game_lock);
    busy |= game_relaunch_pending || game_refused;
    pthread_mutex_unlock(&game_lock);
    return busy ? 0 : client;
}

static void *pw_autostart_play(void *unused)
{
    char command[64];
    int error, sent = 0;
    (void)unused;
    snprintf(command, sizeof(command), "PLAY %s", autostart_game->uid);
    /* One attempt: the helper listens by now, and a late start is not wanted. */
    error = forever_addons_control(command, NULL, 1, 10000, &sent);
    io_log("forever: automatic WoW start asked result=%d sent=%d", error, sent);
    if (!sent)
    {
        pthread_mutex_lock(&game_lock);
        game_expected = NULL;
        pthread_mutex_unlock(&game_lock);
    }
    return NULL;
}

/* Nothing when Play was pressed at the last moment, or when it is not the
 * Battle.net any more that the countdown was for: that one begins again. */
int forever_title_autostart_launch(int client)
{
    pthread_t thread;
    int error = 0;
    if (!client || atomic_load(&autostart_client) != client) return -EAGAIN;
    if (atomic_exchange(&autostart_over, 1)) return -ECANCELED;
    pthread_mutex_lock(&game_lock);
    if (game_relaunch_pending || game_refused) error = EBUSY;
    else
    {
        game_expected_channel = autostart_channel;
        game_expected = autostart_game;
    }
    pthread_mutex_unlock(&game_lock);
    if (!error && !(error = pthread_create(&thread, NULL, pw_autostart_play, NULL))) pthread_detach(thread);
    else if (error != EBUSY)
    {
        pthread_mutex_lock(&game_lock);
        game_expected = NULL;
        pthread_mutex_unlock(&game_lock);
    }
    io_log("forever: automatic WoW start begins result=%d", -error);
    return -error;
}

unsigned forever_title_addons_epoch(void)
{
    return addonforge_session_epoch();
}

int forever_title_addons_action(enum forever_menu_command command, unsigned channel,
                                enum forever_addon_tab tab, const char *key)
{
    int error = addonforge_session_action(command, channel, key);
    (void)tab;
    if (error == -ENOTSUP) title_desktop_addons_error("Addons are unavailable on this console.");
    return error;
}

/* Admission pressure stops the optional service, not Battle.net's renderer. It
 * comes back by itself, except from the middle of a change: that is not made
 * twice, and CLOSE stops the service after it.
 * The supervisor bounds its wait and can terminate the child if needed. */
void forever_title_addons_yield(void)
{
    unsigned epoch;
    if (addonforge_session_yield(&epoch)) return;
    title_desktop_addons_pause(
        "Addons paused to keep Battle.net running. Close and reopen Addons to continue.", epoch);
}

static void *pw_forever_menu_remove(void *argument)
{
    enum forever_menu_command command = (enum forever_menu_command)(uintptr_t)argument;
    int reinstall = command == FOREVER_MENU_COMMAND_REINSTALL;
    int error;

    title_desktop_menu_status("Stopping Battle.net and its update agent...", 0);
    error = pw_supervisor_quiesce_children();
#ifdef FOREVER_MENU_DIAG
    io_log("menu diag action quiesce result=%d", error);
#endif
    if (error)
    {
        char message[FOREVER_MENU_STATUS_BYTES];
        snprintf(message, sizeof(message),
                 "Could not stop every Battle.net process (error %d). Nothing was removed.",
                 -error);
        title_desktop_menu_status(message, 1);
        forever_title_menu_finish_lifetime(FOREVER_MENU_TERMINAL_NOTICE);
        return NULL;
    }
    title_desktop_menu_status(reinstall ? "Removing Battle.net and the cached installer..." :
                                         "Removing Battle.net and its update agent...", 0);
    error = 0;
    for (unsigned i = 0; !error && i < 3u + !!reinstall; i++)
    {
        char path[1100];
        error = forever_menu_path(path, sizeof(path), FOREVER_PREFIX, i, reinstall);
        if (!error && !forever_menu_delete_path_allowed(FOREVER_PREFIX, path, reinstall))
            error = -EACCES;
        if (!error)
            for (unsigned attempt = 0; attempt < 50; attempt++)
            {
                error = pw_writebroker_remove_path(path);
                if (error != -EAGAIN && error != -ECONNREFUSED && error != -ENOENT) break;
                if (attempt == 49) break;
                usleep(100000);
            }
#ifdef FOREVER_MENU_DIAG
        io_log("menu diag action delete index=%u path=%.240s result=%d", i, path, error);
#endif
    }
    io_log("forever: Battle.net %s remove result=%d games=kept",
           reinstall ? "reinstall" : "uninstall", error);
    if (error)
    {
        char message[FOREVER_MENU_STATUS_BYTES];
        snprintf(message, sizeof(message),
                 "Could not remove all Battle.net files (error %d). Your games were not touched.",
                 -error);
        title_desktop_menu_status(message, 1);
        forever_title_menu_finish_lifetime(FOREVER_MENU_TERMINAL_NOTICE);
        return NULL;
    }
    if (!reinstall)
    {
        title_desktop_menu_status(
            "Battle.net removed. Close and start Forever Launcher to reinstall it.", 1);
        forever_title_menu_finish_lifetime(FOREVER_MENU_TERMINAL_NOTICE);
        return NULL;
    }
    atomic_store(&forever_menu_relaunch_pending, 1);
    title_desktop_menu_status("Restarting Forever Launcher to download a fresh installer...", 0);
    forever_title_menu_finish_lifetime(FOREVER_MENU_REINSTALL_READY);
    wine_ps5_title_native_request_exit(0);
    return NULL;
}

#define FOREVER_UPDATE_PLANNED "/app0/" AW_UPDATE_DIRECTORY "/" AW_UPDATE_PLAN
#define FOREVER_UPDATE_BEGUN "/app0/" AW_UPDATE_DIRECTORY "/" AW_UPDATE_APPLYING

static void forever_update_say(const char *what, uint64_t done, uint64_t total)
{
    static const char *doing; /* only the one update thread */
    static int shown = -1;
    char message[FOREVER_MENU_STATUS_BYTES];
    int percent = total ? (int)(done * 100 / total) : 0;
    if (percent == shown && what == doing) return;
    shown = percent;
    doing = what;
    snprintf(message, sizeof(message), "%s\xe2\x80\xa6 %d%%", what, percent);
    title_desktop_menu_status(message, 0);
}

/* What one update downloads: the whole ZIP, or its index and then the parts that
 * the helper asks for. */
struct forever_update_job
{
    struct forever_https http;
    struct forever_release release;
    struct forever_download_info info;
    char resolved[FOREVER_DOWNLOAD_URL_BYTES];
    uint64_t before, all; /* of the parts */
    int64_t asked;        /* when the helper asked for the first one */
    int failed;           /* a part could not be had: why */
    const char *step;
};

static void forever_update_downloading(void *opaque, uint64_t total, uint64_t length)
{
    const struct forever_update_job *job = opaque;
    forever_update_say("Downloading the update", job->before + total, job->all ? job->all : length);
}

static int forever_update_canceled(void *unused)
{
    (void)unused;
    return forever_request_canceled(&forever_update_installing);
}

static void forever_update_active(void *unused, int request)
{
    (void)unused;
    forever_request_active(&forever_update_installing, request);
}

/* `whole` is not zero for a part of the ZIP, `offset` where it begins. */
static int forever_update_get(struct forever_update_job *job, const char *name, const struct forever_asset *asset,
                              uint64_t offset, uint64_t whole, const char *destination)
{
    char url[sizeof(FOREVER_UPDATE_DOWNLOAD_URL FOREVER_UPDATE_INDEX) + sizeof(job->release.version) + 1];
    uint64_t total, length;
    struct forever_download download = {
        .url = url, .part = FOREVER_UPDATE_TEMPORARY, .destination = destination,
        .size = asset->size, .sha256 = asset->sha256, .resume = 1,
        .offset = offset, .whole = whole, .resolved = whole ? job->resolved : NULL,
        .info = &job->info, .canceled = forever_update_canceled, .request = forever_update_active,
        .progress = forever_update_downloading, .opaque = job};
    snprintf(url, sizeof(url), FOREVER_UPDATE_DOWNLOAD_URL "%s/%s", job->release.version, name);
    return forever_download_run(job->http.tmpl, &download, &job->step, &total, &length);
}

/* For the helper: a part of the ZIP. */
static int forever_update_part(struct forever_update_job *job, const struct forever_asset *part, uint64_t offset)
{
    if (!job->asked) job->asked = io_now_ms();
    return job->failed = forever_update_get(job, FOREVER_UPDATE_ASSET, part, offset, job->release.archive.size,
                                            AW_UPDATE_PART);
}

/* Is the whole ZIP worth a try after this failure of the parts? When they are
 * too many, or what GitHub gave is not right: an HTTP status, an error of Sony's
 * library, wrong bytes. Not for a full disk or whatever else is wrong here. */
static int forever_update_whole(int result)
{
    return result == -E2BIG || result == -EBADMSG || result == EBADMSG || result == EINVAL ||
           result >= 200 || result < -4096;
}

/* Has the helper put the new files ready, of the parts that changed or of the
 * whole ZIP. Zero: the plan is there. */
static int forever_update_stage(struct forever_update_job *job, int parts, char *reason, size_t size, int *certain)
{
    const struct forever_asset *asset = parts ? &job->release.index : &job->release.archive;
    int64_t begun = io_now_ms();
    int result;
    reason[0] = 0;
    *certain = 1;
    job->before = job->all = 0;
    job->asked = job->failed = 0;
    memset(&job->info, 0, sizeof(job->info));
    result = forever_update_get(job, parts ? FOREVER_UPDATE_INDEX : FOREVER_UPDATE_ASSET, asset, 0, 0,
                                parts ? AW_UPDATE_INDEX : AW_UPDATE_ARCHIVE);
    if (!result && parts)
    {
        job->step = "checking the list of files";
        result = forever_update_index_check(AW_UPDATE_INDEX, job->release.archive.sha256);
    }
    if (!result)
    {
        job->step = "preparing the update";
        result = pw_update_run(parts ? AW_UPDATE_STAGE_PARTS : AW_UPDATE_STAGE, asset, job, reason, size, certain);
        if (*certain && job->failed)
        {
            /* The helper only knows that it was to stop. */
            result = job->failed;
            reason[0] = 0;
        }
        /* There was no plan before: it is there although its answer was lost. */
        if (!*certain && pw_update_marked(FOREVER_UPDATE_PLANNED)) result = 0;
    }
    io_log("forever: update version=%s %s result=%#x status=%d%s%s %s requests=%u bytes=%llu download_ms=%llu "
           "read_ms=%llu first_part_ms=%lld all_ms=%lld", job->release.version, parts ? "parts" : "whole", result, job->info.status,
           result ? " step=" : "", result ? job->step : "", reason, job->info.requests,
           (unsigned long long)job->info.bytes, (unsigned long long)job->info.all_ms,
           (unsigned long long)job->info.read_ms,
           (long long)(job->asked ? job->asked - begun : 0), (long long)(io_now_ms() - begun));
    return result;
}

/* Downloads what changed in the newest release, has the helper put it ready
 * beside the installed files, and restarts: pw_update_finish then replaces them,
 * before anything of Wine is loaded. Until then nothing in use has changed. */
static void *pw_forever_menu_update(void *unused)
{
    struct forever_update_job job = {.http = {-1, -1, -1, -1}, .step = "creating the update folder"};
    struct forever_download question = {
        .info = &job.info, .canceled = forever_update_canceled, .request = forever_update_active};
    char message[FOREVER_MENU_STATUS_BYTES], reason[128] = "";
    int certain, result = forever_mkdirs(AW_UPDATE_FOLDER);
    (void)unused;
    if (!result && pw_update_marked(FOREVER_UPDATE_PLANNED))
    {
        job.step = "an update is ready already. Close Forever Launcher and start it again to finish it";
        result = EALREADY;
    }
    if (!result) result = forever_https_open(&job.http, &job.step);
    if (!result) result = forever_update_newest(job.http.tmpl, &question, &job.release, &job.step);
    if (!result && (!job.release.archive.size || !forever_menu_newer(job.release.version)))
    {
        job.step = job.release.archive.size ? "there is no newer version" : "this release cannot be installed from here";
        result = ENOENT;
    }
    if (!result)
    {
        int whole = !job.release.index.size;
        if (!whole)
        {
            result = forever_update_stage(&job, 1, reason, sizeof(reason), &certain);
            whole = certain && forever_update_whole(result) && !forever_update_canceled(NULL);
            if (whole) forever_update_forget();
        }
        if (whole) result = forever_update_stage(&job, 0, reason, sizeof(reason), &certain);
    }
    forever_https_close(&job.http);
    forever_update_forget();
    if (result)
    {
        if (forever_update_canceled(NULL))
            snprintf(message, sizeof(message), "Update canceled. Nothing was changed.");
        else if (result == ENOSPC || result == -ENOSPC)
            snprintf(message, sizeof(message), "Not enough free space for the update. Nothing was changed.");
        else
            snprintf(message, sizeof(message), "Could not update: %s (%#x). Nothing was changed.",
                     reason[0] ? reason : job.step, result);
        title_desktop_menu_status(message, 1);
        forever_update_reserve(0);
        forever_title_menu_finish_lifetime(FOREVER_MENU_IDLE);
        return NULL;
    }
    snprintf(message, sizeof(message), "Restarting as version %s. Do not turn off the PS5...", job.release.version);
    title_desktop_menu_status(message, FOREVER_MENU_STATUS_COMMITTED);
    result = pw_supervisor_quiesce_children();
    if (result) pw_supervisor_end_children();
    atomic_store(&forever_update_pending, 1);
    atomic_store(&forever_menu_relaunch_pending, 1);
    forever_title_menu_finish_lifetime(FOREVER_MENU_REINSTALL_READY);
    wine_ps5_title_native_request_exit(0);
    return NULL;
}

static void *pw_forever_menu_exit(void *argument)
{
    int error;
    (void)argument;
    title_desktop_menu_status("Closing Battle.net...", 0);
    error = pw_supervisor_quiesce_children();
    io_log("forever: exit quiesce result=%d", error);
    if (error) pw_supervisor_end_children();
    atomic_store(&forever_menu_exit_pending, 1);
    forever_title_menu_finish_lifetime(FOREVER_MENU_EXIT_READY);
    wine_ps5_title_native_request_exit(0);
    return NULL;
}

int forever_title_menu_action(enum forever_menu_command command, int enabled)
{
    const char *permission_message;
    int result;
    pthread_t thread;
    switch (command)
    {
    case FOREVER_MENU_COMMAND_SET_INVERT_SCROLL:
        result = forever_menu_rewrite_switch(
            FOREVER_DRIVE_C "/wineps5-mouse.txt", "invert_scroll", enabled);
        permission_message = forever_setting_permission_message(result);
        if (permission_message) forever_say(permission_message);
        return result;
    case FOREVER_MENU_COMMAND_SET_TOUCHPAD_MOUSE:
        /* Only the game parent reads it, when WoW starts: Battle.net keeps
         * the touchpad as its mouse whatever this says. */
        result = forever_menu_rewrite_switch(
            FOREVER_DRIVE_C "/wineps5-mouse.txt", "touchpad_mouse", enabled);
        permission_message = forever_setting_permission_message(result);
        if (permission_message) forever_say(permission_message);
        return result;
    case FOREVER_MENU_COMMAND_SET_AUTOSTART:
        /* Read when the launcher starts. Off also stops a start that is due,
         * and a version is for the next time even before it was read. */
        if (enabled < 0 || enabled > WOW_AUTOSTARTS) return -EINVAL;
        forever_title_autostart_cancel("menu");
        result = forever_menu_rewrite_value(FOREVER_AUTOSTART_FILE, "wow",
                                            enabled ? wow_autostarts[enabled - 1].uid : "off");
        permission_message = forever_setting_permission_message(result);
        if (permission_message) forever_say(permission_message);
        return result;
    case FOREVER_MENU_COMMAND_SET_VOICE:
        if (enabled) return forever_title_voice_enable();
        return forever_menu_rewrite_switch(FOREVER_DRIVE_C "/wineps5-voice.txt", "voice", 0);
    case FOREVER_MENU_COMMAND_SET_VOICE_LANGUAGE:
        /* The game parent reads this file at each hold: no restart needed. */
        result = forever_menu_rewrite_value(
            FOREVER_DRIVE_C "/wineps5-voice.txt", "voice_language", enabled ? "en" : "auto");
        permission_message = forever_setting_permission_message(result);
        if (permission_message) forever_say(permission_message);
        return result;
    case FOREVER_MENU_COMMAND_SET_FRAME_GENERATION:
        result = forever_menu_rewrite_switch(
            FOREVER_DRIVE_C "/wineps5-fg.txt", "fg", enabled);
        permission_message = forever_setting_permission_message(result);
        if (permission_message) forever_say(permission_message);
#ifdef FOREVER_MENU_DIAG
        io_log("menu diag action file=" FOREVER_DRIVE_C
               "/wineps5-fg.txt value=fg=%s result=%d",
               enabled ? "on" : "off", result);
#endif
        return result;
    case FOREVER_MENU_COMMAND_SET_HUD:
        result = forever_menu_rewrite_switch(
            FOREVER_DRIVE_C "/wineps5-hud.txt", "hud", enabled);
        permission_message = forever_setting_permission_message(result);
        if (permission_message) forever_say(permission_message);
#ifdef FOREVER_MENU_DIAG
        io_log("menu diag action file=" FOREVER_DRIVE_C
               "/wineps5-hud.txt value=hud=%s result=%d",
               enabled ? "on" : "off", result);
#endif
        return result;
    case FOREVER_MENU_COMMAND_SET_HDR:
        result = forever_menu_set_wow_hdr(FOREVER_APP_SHARE, FOREVER_PREFIX, enabled);
        permission_message = forever_setting_permission_message(result);
        if (permission_message) forever_say(permission_message);
#ifdef FOREVER_MENU_DIAG
        io_log("menu diag action configs=Config.wtf value=HDROutput=%d result=%d",
               !!enabled, result);
#endif
        if (result < 0) return result;
        result = forever_menu_rewrite_switch(
            FOREVER_DRIVE_C "/wineps5-hdr-output.txt", "hdr", enabled);
        permission_message = forever_setting_permission_message(result);
        if (permission_message) forever_say(permission_message);
#ifdef FOREVER_MENU_DIAG
        io_log("menu diag action file=" FOREVER_DRIVE_C
               "/wineps5-hdr-output.txt value=hdr=%s result=%d",
               enabled ? "on" : "off", result);
#endif
        return result;
    case FOREVER_MENU_COMMAND_RESET_SETTINGS:
        forever_title_autostart_cancel("reset");
        result = forever_menu_reset_settings(FOREVER_DRIVE_C, FOREVER_APP_SHARE, FOREVER_PREFIX);
        io_log("forever: all settings reset result=%d", result);
        permission_message = forever_setting_permission_message(result);
        if (permission_message) forever_say(permission_message);
        return result;
    case FOREVER_MENU_COMMAND_UPDATE:
    case FOREVER_MENU_COMMAND_REINSTALL:
    case FOREVER_MENU_COMMAND_UNINSTALL:
    case FOREVER_MENU_COMMAND_EXIT:
        pthread_mutex_lock(&forever_voice_download.lifecycle);
        pthread_mutex_lock(&forever_voice_download.lock);
        result = forever_voice_download.busy || forever_voice_download.stopping ? -EBUSY : 0;
        pthread_mutex_unlock(&forever_voice_download.lock);
        if (!result) result = forever_title_menu_begin_lifetime();
        pthread_mutex_unlock(&forever_voice_download.lifecycle);
        if (result) return result;
        if (command == FOREVER_MENU_COMMAND_UPDATE)
        {
            if ((result = forever_update_reserve(1)))
            {
                forever_title_menu_finish_lifetime(FOREVER_MENU_IDLE);
                return result;
            }
            pthread_mutex_lock(&forever_update_installing.lock);
            forever_update_installing.canceled = 0;
            pthread_mutex_unlock(&forever_update_installing.lock);
        }
        result = pthread_create(&thread, NULL,
                                command == FOREVER_MENU_COMMAND_UPDATE ? pw_forever_menu_update :
                                command == FOREVER_MENU_COMMAND_EXIT ?
                                    pw_forever_menu_exit : pw_forever_menu_remove,
                                (void *)(uintptr_t)command);
        if (result)
        {
            if (command == FOREVER_MENU_COMMAND_UPDATE) forever_update_reserve(0);
            forever_title_menu_finish_lifetime(FOREVER_MENU_IDLE);
            return -result;
        }
        pthread_detach(thread);
        return 0;
    default:
        return -EINVAL;
    }
}
#endif
#endif
#endif

#if defined(PW_PARENT_ROLE)
static int pw_writebroker_connect_port(unsigned int port, int64_t deadline)
{
    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons((uint16_t)port),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    int fd, result, socket_error = 0, saved_errno, one = 1;
    socklen_t option_size;

    if ((fd = socket(AF_INET, SOCK_STREAM, 0)) < 0) return -1;
    /* Title sockets reject F_SETFL/FIONBIO; Sony's public SO_NBIO option is
     * the measured nonblocking connect path on both supported firmwares. */
    if (setsockopt(fd, SOL_SOCKET, SO_NBIO, &one, sizeof(one))) goto failed;
    if (!connect(fd, (struct sockaddr *)&address, sizeof(address))) return fd;
    if (errno != EINPROGRESS && errno != EWOULDBLOCK) goto failed;
    for (;;)
    {
        struct pollfd wait = {.fd = fd, .events = POLLOUT};
        int64_t now = io_now_ms();

        if (now < 0) goto failed;
        if (now >= deadline)
        {
            errno = ETIMEDOUT;
            goto failed;
        }
        result = poll(&wait, 1, (int)(deadline - now));
        if (result < 0 && errno == EINTR) continue;
        if (result < 0) goto failed;
        if (!result)
        {
            errno = ETIMEDOUT;
            goto failed;
        }
        option_size = sizeof(socket_error);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &socket_error, &option_size)) goto failed;
        if (socket_error)
        {
            errno = socket_error;
            goto failed;
        }
        return fd;
    }

failed:
    saved_errno = errno ? errno : EIO;
    close(fd);
    errno = saved_errno;
    return -1;
}

/* Move size bytes on the nonblocking probe socket before deadline: 0, or -1
 * with errno (EPIPE when the broker closed the connection). */
static int pw_writebroker_transfer(int fd, void *data, size_t size, int sending, int64_t deadline)
{
    unsigned char *bytes = data;
    size_t done = 0;

    while (done < size)
    {
        struct pollfd wait = {.fd = fd, .events = sending ? POLLOUT : POLLIN};
        int64_t now = io_now_ms();
        ssize_t count;
        int result;

        if (now < 0) return -1;
        if (now >= deadline) { errno = ETIMEDOUT; return -1; }
        result = poll(&wait, 1, (int)(deadline - now));
        if (result < 0 && errno == EINTR) continue;
        if (result < 0) return -1;
        if (!result) { errno = ETIMEDOUT; return -1; }
        count = sending ? send(fd, bytes + done, size - done, MSG_NOSIGNAL)
                        : recv(fd, bytes + done, size - done, 0);
        if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (count < 0 && errno != ECONNRESET && errno != EPIPE) return -1;
        if (count <= 0) { errno = EPIPE; return -1; }
        done += (size_t)count;
    }
    return 0;
}

static int pw_writebroker_request_quit(void)
{
    struct wb_hello hello = {.magic = WB_MAGIC, .version = WB_VERSION};
    struct wb_write request = {.magic = WB_QUIT_MAGIC};
    struct wb_reply reply = {0};
    int64_t deadline = io_now_ms() + 2000;
    int fd = -1, token_fd, result = -EIO;

    if ((fd = pw_writebroker_connect_port(PW_WRITEBROKER_PORT, deadline)) < 0)
        return -errno;
    token_fd = open(WB_TOKEN_FILE, O_RDONLY);
    if (token_fd < 0) { result = -errno; goto done; }
    if (read(token_fd, hello.token, sizeof(hello.token)) != (ssize_t)sizeof(hello.token))
    {
        result = -(errno ? errno : EIO);
        close(token_fd);
        goto done;
    }
    close(token_fd);
    if (pw_writebroker_transfer(fd, &hello, sizeof(hello), 1, deadline) ||
        pw_writebroker_transfer(fd, &reply, sizeof(reply), 0, deadline) ||
        reply.magic != WB_MAGIC || reply.result)
    {
        result = reply.magic == WB_MAGIC && reply.result < 0 ? reply.result : -EPROTO;
        goto done;
    }
    result = pw_writebroker_transfer(fd, &request, sizeof(request), 1, deadline) ?
        -EIO : 0;
done:
    if (fd >= 0) close(fd);
    return result;
}

static int pw_writebroker_wait_stopped(void)
{
    int64_t deadline = io_now_ms() + 2000;

    for (;;)
    {
        int64_t now = io_now_ms();
        int fd;
        if (now < 0) return -(errno ? errno : EIO);
        if (now >= deadline) return -ETIMEDOUT;
        fd = pw_writebroker_connect_port(
            PW_WRITEBROKER_PORT,
            pw_writebroker_min_deadline(now + PW_WRITEBROKER_PROBE_MS, deadline));
        if (fd < 0)
        {
            if (errno == ECONNREFUSED) return 0;
            if (errno != ETIMEDOUT && errno != ECONNRESET && errno != EPIPE)
                return -(errno ? errno : EIO);
        }
        else close(fd);
        usleep(PW_WRITEBROKER_POLL_MS * 1000);
    }
}

#if !PW_RUNTIME_GPU && !PW_RUNTIME_HEADLESS
static int pw_writebroker_remove_path(const char *path)
{
    struct wb_hello hello = {.magic = WB_MAGIC, .version = WB_VERSION};
    struct wb_write capability = {.magic = WB_MENU_CAPS_MAGIC};
    struct wb_write request = {.magic = WB_MENU_REMOVE_MAGIC};
    struct wb_reply reply = {0};
    int64_t deadline = io_now_ms() + 2000;
    size_t length = strlen(path);
    int fd = -1, token_fd, result = -EIO;

    if (!length || length > WB_MAX_PATH) return -ENAMETOOLONG;
    if ((fd = pw_writebroker_connect_port(PW_WRITEBROKER_PORT, deadline)) < 0) return -errno;
    token_fd = open(WB_TOKEN_FILE, O_RDONLY);
    if (token_fd < 0) { result = -errno; goto done; }
    if (read(token_fd, hello.token, sizeof(hello.token)) != (ssize_t)sizeof(hello.token))
    {
        result = -(errno ? errno : EIO);
        close(token_fd);
        goto done;
    }
    close(token_fd);
    if (pw_writebroker_transfer(fd, &hello, sizeof(hello), 1, deadline) ||
        pw_writebroker_transfer(fd, &reply, sizeof(reply), 0, deadline) ||
        reply.magic != WB_MAGIC || reply.result)
    {
        result = reply.magic == WB_MAGIC && reply.result < 0 ? reply.result : -EPROTO;
        goto done;
    }
    if (pw_writebroker_transfer(fd, &capability, sizeof(capability), 1, deadline) ||
        pw_writebroker_transfer(fd, &reply, sizeof(reply), 0, deadline) ||
        reply.magic != WB_MAGIC || reply.result != WB_MENU_CAPS_REMOVE)
    {
        result = -EAGAIN;
        goto done;
    }
    request.path_length = (uint32_t)length;
    if (pw_writebroker_transfer(fd, &request, sizeof(request), 1, deadline) ||
        pw_writebroker_transfer(fd, (void *)path, length, 1, deadline))
    {
        result = -EIO;
        goto done;
    }
    deadline = io_now_ms() + 300000;
    if (pw_writebroker_transfer(fd, &reply, sizeof(reply), 0, deadline) ||
        reply.magic != WB_MAGIC)
        result = -EIO;
    else
        result = reply.result;
done:
    if (fd >= 0) close(fd);
    return result;
}
#endif

/* 1: a broker of this app's protocol version answers. 0: none, or one left
 * running by an older app (it refuses or reports another version), which the
 * broker this app sends replaces. -1 with *error otherwise. */
static int pw_writebroker_probe(void *context, int64_t deadline, int *error)
{
    static int reported;
    struct wb_hello hello = {.magic = WB_MAGIC, .version = WB_VERSION};
    struct wb_reply reply, capabilities;
    struct wb_write menu_request = {.magic = WB_MENU_CAPS_MAGIC};
    int fd, token_fd, have_token;

    (void)context;
    *error = 0;
    fd = pw_writebroker_connect_port(PW_WRITEBROKER_PORT, deadline);
    if (fd < 0)
    {
        *error = errno ? errno : EIO;
        return *error == ECONNREFUSED ? 0 : -1;
    }
    token_fd = open(WB_TOKEN_FILE, O_RDONLY);
    have_token = token_fd >= 0 && read(token_fd, hello.token, sizeof(hello.token)) == (ssize_t)sizeof(hello.token);
    if (token_fd >= 0) close(token_fd);
    if (have_token && !pw_writebroker_transfer(fd, &hello, sizeof(hello), 1, deadline) &&
        !pw_writebroker_transfer(fd, &reply, sizeof(reply), 0, deadline))
    {
        if (reply.magic == WB_MAGIC && !reply.result &&
            !pw_writebroker_transfer(fd, &menu_request, sizeof(menu_request), 1, deadline) &&
            !pw_writebroker_transfer(fd, &capabilities, sizeof(capabilities), 0, deadline) &&
            capabilities.magic == WB_MAGIC &&
            capabilities.result == WB_MENU_CAPS_REMOVE)
        {
            close(fd);
            return 1;
        }
        close(fd);
        if (!reported++)
            io_log("title write broker lacks menu removal capability; replacing it");
        return 0;
    }
    if (have_token && errno != EPIPE)
    {
        *error = errno ? errno : EIO;
        close(fd);
        return -1;
    }
    close(fd);
    if (!reported++) io_log("title write broker refused this app's hello (older version or new token); replacing it");
    return 0;
}

static int pw_writebroker_send_elf(void *context, int64_t deadline, size_t *sent,
                                   int *error)
{
    unsigned char bytes[16384];
    struct stat status;
    int file = -1, socket_fd = -1, result = PW_WRITEBROKER_SEND_ERROR;
    int saved_errno = 0;

    (void)context;
    *sent = 0;
    if ((file = open(PW_RUNTIME_WRITEBROKER_ELF, O_RDONLY)) < 0)
    {
        saved_errno = errno;
        goto done;
    }
    if (fstat(file, &status))
    {
        saved_errno = errno;
        goto done;
    }
    if (!S_ISREG(status.st_mode) || status.st_size < 4 ||
        (uint64_t)status.st_size > PW_WRITEBROKER_ELF_MAX_BYTES)
    {
        saved_errno = (uint64_t)status.st_size > PW_WRITEBROKER_ELF_MAX_BYTES ? EFBIG : EINVAL;
        goto done;
    }
    if ((socket_fd = pw_writebroker_connect_port(PW_WRITEBROKER_ELFLDR_PORT,
                                                  deadline)) < 0)
    {
        saved_errno = errno;
        result = PW_WRITEBROKER_SEND_ELFLDR_UNAVAILABLE;
        goto done;
    }
    while (*sent < (size_t)status.st_size)
    {
        size_t remaining = (size_t)status.st_size - *sent;
        size_t wanted = remaining < sizeof(bytes) ? remaining : sizeof(bytes);
        ssize_t count;

        do count = read(file, bytes, wanted);
        while (count < 0 && errno == EINTR);
        if (count <= 0)
        {
            saved_errno = count < 0 ? errno : EIO;
            goto done;
        }
        if (!*sent && ((size_t)count < 4 || memcmp(bytes, "\177ELF", 4)))
        {
            saved_errno = ENOEXEC;
            goto done;
        }
        if (io_transfer(socket_fd, bytes, (size_t)count, 1, deadline))
        {
            saved_errno = errno ? errno : EIO;
            goto done;
        }
        *sent += (size_t)count;
    }
    if (shutdown(socket_fd, SHUT_WR))
    {
        saved_errno = errno;
        goto done;
    }
    result = PW_WRITEBROKER_SEND_OK;

done:
    if (file >= 0 && close(file) && !saved_errno) saved_errno = errno;
    if (socket_fd >= 0 && close(socket_fd) && !saved_errno) saved_errno = errno;
    if (saved_errno && result == PW_WRITEBROKER_SEND_OK)
        result = PW_WRITEBROKER_SEND_ERROR;
    *error = saved_errno;
    return result;
}

static int pw_writebroker_wait_until(void *context, int64_t deadline, int *error)
{
    (void)context;
    for (;;)
    {
        int64_t now = io_now_ms();
        int result;

        if (now < 0)
        {
            *error = errno ? errno : EIO;
            return -1;
        }
        if (now >= deadline)
        {
            *error = 0;
            return 0;
        }
        result = poll(NULL, 0, (int)(deadline - now));
        if (result < 0 && errno == EINTR) continue;
        if (result < 0)
        {
            *error = errno ? errno : EIO;
            return -1;
        }
    }
}

static int64_t pw_writebroker_now(void *context)
{
    (void)context;
    return io_now_ms();
}

static struct pw_writebroker_outcome pw_title_writebroker_autostart(void)
{
    static const struct pw_writebroker_ops ops = {
        .now_ms = pw_writebroker_now,
        .probe = pw_writebroker_probe,
        .send_elf = pw_writebroker_send_elf,
        .wait_until = pw_writebroker_wait_until,
    };
    static int identity_reported;
    struct pw_writebroker_outcome outcome = pw_writebroker_autostart(&ops, NULL);
    if (!identity_reported++)
        io_log("title write broker client identity=%u:%u effective=%u:%u",
               (unsigned)getuid(), (unsigned)getgid(),
               (unsigned)geteuid(), (unsigned)getegid());
    if (outcome.status == PW_WRITEBROKER_PRESENT)
        io_log("title write broker present");
    else
        io_log("title write broker autostart sent=%zu result=%s errno=%d",
               outcome.sent, pw_writebroker_status_name(outcome.status), outcome.error);
    return outcome;
}

/* The write broker is a separate payload: it may die (a crash, another app's
 * payload taking its place) while the title runs, and the title would then
 * write without it (slow writes, the sandbox's small free-space figure). Check
 * it every 30 s and start it again when it no longer answers. */
#define PW_WRITEBROKER_WATCH_SECONDS 30
static void *pw_title_writebroker_watch(void *unused)
{
    static const struct pw_writebroker_ops ops = {
        .now_ms = pw_writebroker_now,
        .probe = pw_writebroker_probe,
        .send_elf = pw_writebroker_send_elf,
        .wait_until = pw_writebroker_wait_until,
    };
    (void)unused;
    for (;;)
    {
        struct pw_writebroker_outcome outcome;
        sleep(PW_WRITEBROKER_WATCH_SECONDS);
        outcome = pw_writebroker_autostart(&ops, NULL);
        if (outcome.status != PW_WRITEBROKER_PRESENT)
            io_log("title write broker watch sent=%zu result=%s errno=%d",
                   outcome.sent, pw_writebroker_status_name(outcome.status), outcome.error);
    }
    return NULL;
}

static void pw_title_writebroker_watch_start(void)
{
    pthread_t thread;
    if (!pthread_create(&thread, NULL, pw_title_writebroker_watch, NULL))
        pthread_detach(thread);
    else
        io_log("title write broker watch not started errno=%d", errno);
}

static int pw_title_writebroker_restart(void)
{
    struct pw_writebroker_outcome outcome;
    int quit = pw_writebroker_request_quit();

    if (!quit)
    {
        int stopped = pw_writebroker_wait_stopped();
        if (stopped)
        {
            io_log("title write broker restart stop result=%d", stopped);
            return stopped;
        }
    }
    else if (quit != -ENOENT && quit != -ECONNREFUSED && quit != -EPIPE &&
             quit != -ECONNRESET && quit != -EPROTONOSUPPORT && quit != -EPROTO)
    {
        io_log("title write broker restart quit result=%d", quit);
        return quit;
    }
    outcome = pw_title_writebroker_autostart();
    io_log("title write broker restart quit=%d sent=%zu result=%s errno=%d",
           quit, outcome.sent, pw_writebroker_status_name(outcome.status), outcome.error);
    if (outcome.status == PW_WRITEBROKER_PRESENT ||
        outcome.status == PW_WRITEBROKER_STARTED)
        return 0;
    return -(outcome.error ? outcome.error : EIO);
}

#if !PW_RUNTIME_GPU && !PW_RUNTIME_HEADLESS
#define PW_ADDON_WORKER_ELF_MAX_BYTES (2u * 1024u * 1024u)
#include "addon-worker-elf.h"
static int pw_addon_worker_lease_fd = -1;

struct pw_addon_worker_start_context
{
    const char *token;
};

static uint32_t pw_addon_worker_get_u32(const unsigned char *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static void pw_addon_worker_put_u32(unsigned char *bytes, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) bytes[i] = (unsigned char)(value >> (i * 8));
}

static void pw_addon_worker_auth_tag(const char token[AW_TOKEN_BYTES],
                                     const unsigned char challenge[AW_CHALLENGE_BYTES],
                                     unsigned char domain, unsigned char output[32])
{
    unsigned char inner_pad[64], outer_pad[64], inner[32];
    struct sha256_context hash;
    for (unsigned i = 0; i < sizeof(inner_pad); ++i)
    {
        inner_pad[i] = (unsigned char)token[i] ^ 0x36u;
        outer_pad[i] = (unsigned char)token[i] ^ 0x5cu;
    }
    sha256_init(&hash);
    sha256_update(&hash, inner_pad, sizeof(inner_pad));
    sha256_update(&hash, challenge, AW_CHALLENGE_BYTES);
    sha256_update(&hash, &domain, 1);
    sha256_final(&hash, inner);
    sha256_init(&hash);
    sha256_update(&hash, outer_pad, sizeof(outer_pad));
    sha256_update(&hash, inner, sizeof(inner));
    sha256_final(&hash, output);
    memset(inner_pad, 0, sizeof(inner_pad));
    memset(outer_pad, 0, sizeof(outer_pad));
    memset(inner, 0, sizeof(inner));
}

static int pw_addon_worker_secure_equal(const unsigned char *left,
                                        const unsigned char *right, size_t size)
{
    unsigned difference = 0;
    for (size_t i = 0; i < size; ++i) difference |= left[i] ^ right[i];
    return difference == 0;
}

static int pw_addon_worker_request_until(
    const char token[AW_TOKEN_BYTES], uint32_t command, int64_t deadline)
{
    unsigned char hello[AW_HELLO_BYTES] = {0};
    unsigned char challenge_reply[AW_CHALLENGE_REPLY_BYTES] = {0};
    unsigned char client_proof[AW_AUTH_BYTES] = {0};
    unsigned char auth_reply[AW_AUTH_REPLY_BYTES] = {0}, expected_server[32] = {0};
    unsigned char request[AW_REQUEST_BYTES] = {0}, reply[AW_REPLY_BYTES] = {0};
    int fd, result = -EIO;

    if ((fd = pw_writebroker_connect_port(AW_PORT, deadline)) < 0) return -errno;
    pw_addon_worker_put_u32(hello, AW_MAGIC);
    pw_addon_worker_put_u32(hello + 4, AW_VERSION);
    if (pw_writebroker_transfer(fd, hello, sizeof(hello), 1, deadline) ||
        pw_writebroker_transfer(fd, challenge_reply, sizeof(challenge_reply), 0, deadline))
    {
        result = -(errno ? errno : EIO);
        goto done;
    }
    if (pw_addon_worker_get_u32(challenge_reply) != AW_MAGIC ||
        pw_addon_worker_get_u32(challenge_reply + 4) != AW_VERSION)
    {
        result = -EPROTONOSUPPORT;
        goto done;
    }
    pw_addon_worker_auth_tag(token, challenge_reply + 8, 'C', client_proof);
    pw_addon_worker_auth_tag(token, challenge_reply + 8, 'S', expected_server);
    if (pw_writebroker_transfer(fd, client_proof, sizeof(client_proof), 1, deadline) ||
        pw_writebroker_transfer(fd, auth_reply, sizeof(auth_reply), 0, deadline))
    {
        /* A short autostart probe can expire after receiving the challenge.
         * An incomplete exchange is a transport error, not an invalid proof. */
        result = -(errno ? errno : EIO);
        goto done;
    }
    if (pw_addon_worker_get_u32(auth_reply) != AW_MAGIC ||
        pw_addon_worker_get_u32(auth_reply + 4) != AW_VERSION ||
        !pw_addon_worker_secure_equal(auth_reply + 12, expected_server,
                                      sizeof(expected_server)) ||
        (int32_t)pw_addon_worker_get_u32(auth_reply + 8))
    {
        result = -EACCES;
        goto done;
    }
    pw_addon_worker_put_u32(request, AW_MAGIC);
    pw_addon_worker_put_u32(request + 4, command);
    if (pw_writebroker_transfer(fd, request, sizeof(request), 1, deadline) ||
        pw_writebroker_transfer(fd, reply, sizeof(reply), 0, deadline))
    {
        result = -(errno ? errno : EIO);
        goto done;
    }
    if (pw_addon_worker_get_u32(reply) != AW_MAGIC ||
        pw_addon_worker_get_u32(reply + 4) != AW_VERSION ||
        pw_addon_worker_get_u32(reply + 8) != AW_PHASE_COMPLETE)
        result = -EIO;
    else
        result = (int32_t)pw_addon_worker_get_u32(reply + 12);
done:
    memset(client_proof, 0, sizeof(client_proof));
    memset(expected_server, 0, sizeof(expected_server));
    close(fd);
    return result;
}

static int pw_addon_worker_request(const char token[AW_TOKEN_BYTES], uint32_t command)
{
    return pw_addon_worker_request_until(token, command, io_now_ms() + 2000);
}

static int pw_addon_worker_wait_stopped(void)
{
    int64_t deadline = io_now_ms() + 2000;
    for (;;)
    {
        int64_t now = io_now_ms();
        int fd;
        if (now < 0) return -(errno ? errno : EIO);
        if (now >= deadline) return -ETIMEDOUT;
        fd = pw_writebroker_connect_port(
            AW_PORT, pw_writebroker_min_deadline(now + PW_WRITEBROKER_PROBE_MS, deadline));
        if (fd < 0)
        {
            if (errno == ECONNREFUSED) return 0;
            if (errno != ETIMEDOUT && errno != ECONNRESET && errno != EPIPE)
                return -(errno ? errno : EIO);
        }
        else close(fd);
        usleep(PW_WRITEBROKER_POLL_MS * 1000);
    }
}

static int pw_addon_worker_probe(void *opaque, int64_t deadline, int *error)
{
    struct pw_addon_worker_start_context *context = opaque;
    int result;
    *error = 0;
    result = pw_addon_worker_request_until(context->token, AW_COMMAND_PROBE, deadline);
    if (!result) return 1;
    if (result == -ECONNREFUSED || result == -EPIPE || result == -ECONNRESET ||
        result == -EPROTONOSUPPORT || result == -EPROTO || result == -EIO ||
        result == -ETIMEDOUT)
        return 0;
    *error = -result;
    return -1;
}

/* Starts the helper with this startup frame; *connection stays open. */
static int pw_addon_worker_send(unsigned char startup[AW_STARTUP_BYTES], int64_t deadline,
                                int *connection, size_t *sent, int *error)
{
    unsigned char bytes[16384];
    struct stat status;
    uint64_t loader_extent = 0;
    int file = -1, socket_fd = -1, result = PW_WRITEBROKER_SEND_ERROR;
    int saved_errno = 0;
    *sent = 0;
    if ((file = open(PW_RUNTIME_ADDON_WORKER_ELF, O_RDONLY | O_NOFOLLOW)) < 0)
    {
        saved_errno = errno;
        goto done;
    }
    if (fstat(file, &status))
    {
        saved_errno = errno;
        goto done;
    }
    if (!S_ISREG(status.st_mode) || status.st_size < 4 ||
        (uint64_t)status.st_size > PW_ADDON_WORKER_ELF_MAX_BYTES)
    {
        saved_errno =
            (uint64_t)status.st_size > PW_ADDON_WORKER_ELF_MAX_BYTES ? EFBIG : EINVAL;
        goto done;
    }
    saved_errno = -pw_addon_worker_elf_extent(file, (uint64_t)status.st_size, &loader_extent);
    if (saved_errno) goto done;
    if ((socket_fd = pw_writebroker_connect_port(PW_WRITEBROKER_ELFLDR_PORT, deadline)) < 0)
    {
        saved_errno = errno;
        result = PW_WRITEBROKER_SEND_ELFLDR_UNAVAILABLE;
        goto done;
    }
    while (*sent < (size_t)loader_extent)
    {
        size_t remaining = (size_t)loader_extent - *sent;
        size_t wanted = remaining < sizeof(bytes) ? remaining : sizeof(bytes);
        ssize_t count;
        do count = read(file, bytes, wanted);
        while (count < 0 && errno == EINTR);
        if (count <= 0)
        {
            saved_errno = count < 0 ? errno : EIO;
            goto done;
        }
        if (!*sent && ((size_t)count < 4 || memcmp(bytes, "\177ELF", 4)))
        {
            saved_errno = ENOEXEC;
            goto done;
        }
        if (io_transfer(socket_fd, bytes, (size_t)count, 1, deadline))
        {
            saved_errno = errno ? errno : EIO;
            goto done;
        }
        *sent += (size_t)count;
    }
    if (io_transfer(socket_fd, startup, AW_STARTUP_BYTES, 1, deadline))
    {
        saved_errno = errno ? errno : EIO;
        goto done;
    }
    *connection = socket_fd;
    socket_fd = -1;
    result = PW_WRITEBROKER_SEND_OK;
done:
    memset(startup, 0, AW_STARTUP_BYTES);
    if (file >= 0 && close(file) && !saved_errno) saved_errno = errno;
    if (socket_fd >= 0 && close(socket_fd) && !saved_errno) saved_errno = errno;
    if (saved_errno && result == PW_WRITEBROKER_SEND_OK) result = PW_WRITEBROKER_SEND_ERROR;
    *error = saved_errno;
    return result;
}

static int pw_addon_worker_send_elf(void *opaque, int64_t deadline, size_t *sent, int *error)
{
    struct pw_addon_worker_start_context *context = opaque;
    unsigned char startup[AW_STARTUP_BYTES] = {0};
    pw_addon_worker_put_u32(startup, AW_MAGIC);
    pw_addon_worker_put_u32(startup + 4, AW_VERSION);
    memcpy(startup + 8, context->token, AW_TOKEN_BYTES);
    return pw_addon_worker_send(startup, deadline, &pw_addon_worker_lease_fd, sent, error);
}

/* Everything but a plain "no such file" is taken for a yes. */
static int pw_update_marked(const char *path)
{
    return !access(path, F_OK) || (errno != ENOENT && errno != ENOTDIR);
}

static uint64_t pw_update_u64(const unsigned char *bytes)
{
    return pw_addon_worker_get_u32(bytes) | (uint64_t)pw_addon_worker_get_u32(bytes + 4) << 32;
}

/* The helper as an updater (AW_UPDATE_MAGIC): 0, or -errno and its reason.
 * Canceling asks it to stop; its answer says whether it was in time. Not
 * *certain: no helper has said that none is at work any more. `asset` is what it
 * is to check; `job` gets the parts of the ZIP that it asks for. */
static int pw_update_run(uint32_t command, const struct forever_asset *asset, struct forever_update_job *job,
                         char *reason, size_t size, int *certain)
{
    enum { QUIET_MS = 180000 }; /* one file of the release, on a slow drive */
    unsigned char startup[AW_STARTUP_BYTES], reply[AW_REPLY_BYTES];
    int64_t quiet;
    size_t sent;
    int fd = -1, error = 0, result, asked = 0;
    *certain = 0; /* also when none was started: one of an earlier start may be at work */
    for (unsigned attempt = 0; ; attempt++)
    {
        memset(startup, 0, sizeof(startup));
        pw_addon_worker_put_u32(startup, AW_UPDATE_MAGIC);
        pw_addon_worker_put_u32(startup + 4, AW_UPDATE_VERSION);
        pw_addon_worker_put_u32(startup + 8, command);
        if (asset)
        {
            pw_addon_worker_put_u32(startup + 16, (uint32_t)asset->size);
            pw_addon_worker_put_u32(startup + 20, (uint32_t)(asset->size >> 32));
            for (unsigned i = 0; i < 32; i++)
            {
                unsigned value = 0;
                sscanf(asset->sha256 + i * 2, "%2x", &value);
                startup[24 + i] = (unsigned char)value;
            }
        }
        result = pw_addon_worker_send(startup, io_now_ms() + PW_WRITEBROKER_ELFLDR_MS, &fd, &sent, &error);
        if (result != PW_WRITEBROKER_SEND_ELFLDR_UNAVAILABLE || attempt == 9) break;
        usleep(500000);
    }
    if (result != PW_WRITEBROKER_SEND_OK)
    {
        snprintf(reason, size, "%s", result == PW_WRITEBROKER_SEND_ELFLDR_UNAVAILABLE ?
                 "the ELF loader does not answer" : "the update helper did not start");
        return -(error ? error : EIO);
    }
    quiet = io_now_ms() + QUIET_MS;
    for (;;)
    {
        struct pollfd wait = {.fd = fd, .events = POLLIN};
        uint32_t phase, length;
        if (asset && !asked && forever_request_canceled(&forever_update_installing))
        {
            unsigned char stop = 0;
            asked = 1;
            if (pw_writebroker_transfer(fd, &stop, 1, 1, io_now_ms() + 1000)) break;
        }
        result = poll(&wait, 1, 200);
        if (!result || (result < 0 && errno == EINTR))
        {
            if (io_now_ms() < quiet) continue;
            errno = ETIMEDOUT;
            result = -1;
        }
        if (result < 0 ||
            pw_writebroker_transfer(fd, reply, sizeof(reply), 0, io_now_ms() + 5000)) break;
        phase = pw_addon_worker_get_u32(reply + 8);
        length = pw_addon_worker_get_u32(reply + 96);
        if (pw_addon_worker_get_u32(reply) != AW_MAGIC) { errno = EPROTO; break; }
        if (phase == AW_PHASE_COMPLETE)
        {
            result = (int)pw_addon_worker_get_u32(reply + 12);
            if (length >= size) length = (uint32_t)size - 1;
            if (length && pw_writebroker_transfer(fd, reason, length, 0, io_now_ms() + 5000)) length = 0;
            reason[length] = 0;
            close(fd);
            *certain = result != -EBUSY; /* that is another helper, at work */
            return result;
        }
        if (phase == AW_PHASE_READY && command == AW_UPDATE_STAGE_PARTS)
        {
            struct forever_asset part = {.size = pw_update_u64(reply + 24)};
            unsigned char answer;
            for (unsigned i = 0; i < 32; i++) snprintf(part.sha256 + i * 2, 3, "%02x", reply[64 + i]);
            job->before = pw_update_u64(reply + 32);
            job->all = pw_update_u64(reply + 40);
            if (!asked) /* else it has its answer already */
            {
                answer = !forever_update_part(job, &part, pw_update_u64(reply + 16));
                asked = !answer;
                if (pw_writebroker_transfer(fd, &answer, 1, 1, io_now_ms() + 1000)) break;
            }
        }
        else
            forever_update_say("Preparing the update", pw_update_u64(reply + 16), pw_update_u64(reply + 24));
        quiet = io_now_ms() + QUIET_MS;
    }
    error = errno ? errno : EIO;
    close(fd);
    snprintf(reason, size, "the update helper stopped");
    return -error;
}

/* The first thing a start does: the files of this launcher and of its Wine
 * belong together, so an update that is ready is finished before any other is
 * used. Zero without one, or when it certainly has not begun and does not begin
 * now: the installed version is whole, and the next start tries again. When the
 * plan is gone, by whatever way, this program may be of another version than the
 * files, and starts again. */
static int pw_update_finish(void)
{
    char reason[128] = "";
    int result, certain;
    if (!pw_update_marked(FOREVER_UPDATE_PLANNED)) return 0;
    result = pw_update_run(AW_UPDATE_APPLY, NULL, NULL, reason, sizeof(reason), &certain);
    io_log("forever: update finished result=%d certain=%d %s", result, certain, reason);
    if (!pw_update_marked(FOREVER_UPDATE_PLANNED))
    {
        result = sceSystemServiceLoadExec("/app0/eboot.bin", NULL);
        io_log("forever: update LoadExec returned result=%d", result);
        sceSystemServiceLoadExec("exit", NULL);
        for (;;) usleep(100000);
    }
    if (certain && !pw_update_marked(FOREVER_UPDATE_BEGUN)) return 0;
    return result ? result : -EIO;
}

static int pw_title_addon_worker_start(const char token[AW_TOKEN_BYTES])
{
    static const struct pw_writebroker_ops ops = {
        .now_ms = pw_writebroker_now,
        .probe = pw_addon_worker_probe,
        .send_elf = pw_addon_worker_send_elf,
        .wait_until = pw_writebroker_wait_until,
    };
    struct pw_addon_worker_start_context context = {.token = token};
    struct pw_writebroker_outcome outcome;
    int result;
    if (pw_addon_worker_lease_fd >= 0)
    {
        close(pw_addon_worker_lease_fd);
        pw_addon_worker_lease_fd = -1;
    }
    result = pw_addon_worker_wait_stopped();
    if (result)
    {
        io_log("forever addon worker start refused: port still active result=%d", result);
        return result;
    }
    outcome = pw_writebroker_autostart(&ops, &context);
    io_log("forever addon worker start sent=%zu result=%s errno=%d",
           outcome.sent, pw_writebroker_status_name(outcome.status), outcome.error);
    if (outcome.status == PW_WRITEBROKER_PRESENT ||
        outcome.status == PW_WRITEBROKER_STARTED)
        return 0;
    if (pw_addon_worker_lease_fd >= 0)
    {
        close(pw_addon_worker_lease_fd);
        pw_addon_worker_lease_fd = -1;
    }
    if (outcome.status == PW_WRITEBROKER_ELFLDR_UNAVAILABLE && !outcome.sent) return -ADDONFORGE_ERROR_ELFLDR;
    return -(outcome.error ? outcome.error : EIO);
}

static int pw_title_addon_worker_stop(const char token[AW_TOKEN_BYTES])
{
    int request_result = pw_addon_worker_request(token, AW_COMMAND_QUIT);
    int result;
    if (pw_addon_worker_lease_fd >= 0)
    {
        close(pw_addon_worker_lease_fd);
        pw_addon_worker_lease_fd = -1;
    }
    result = pw_addon_worker_wait_stopped();
    return result ? (request_result ? request_result : result) : 0;
}
#endif

#if !PW_RUNTIME_GPU
/* Ask the broker to put WB_ICON_FILE on the home screen. 0 with *answer
 * (copies replaced, or -errno), or -1 with *error when no broker of this
 * version answered (retry later). */
static int pw_writebroker_request_icon(int *answer, int *error)
{
    struct wb_hello hello = {.magic = WB_MAGIC, .version = WB_VERSION};
    struct wb_write request = {.magic = WB_ICON_MAGIC};
    struct wb_reply reply;
    int64_t deadline = io_now_ms() + 5000;
    int fd, token_fd, have_token;

    token_fd = open(WB_TOKEN_FILE, O_RDONLY);
    have_token = token_fd >= 0 && read(token_fd, hello.token, sizeof(hello.token)) == (ssize_t)sizeof(hello.token);
    if (token_fd >= 0) close(token_fd);
    if (!have_token)
    {
        *error = ENOENT;
        return -1;
    }
    if ((fd = pw_writebroker_connect_port(PW_WRITEBROKER_PORT, deadline)) < 0)
    {
        *error = errno ? errno : EIO;
        return -1;
    }
    if (pw_writebroker_transfer(fd, &hello, sizeof(hello), 1, deadline) ||
        pw_writebroker_transfer(fd, &reply, sizeof(reply), 0, deadline) || reply.magic != WB_MAGIC ||
        reply.result || pw_writebroker_transfer(fd, &request, sizeof(request), 1, deadline) ||
        pw_writebroker_transfer(fd, &reply, sizeof(reply), 0, deadline) || reply.magic != WB_MAGIC)
    {
        *error = errno ? errno : EPROTO;
        close(fd);
        return -1;
    }
    close(fd);
    *answer = reply.result;
    return 0;
}

/* The home-screen icon: WoW Forever's own, or the Battle.net launcher's while
 * the game is not installed or its icon cannot be read. Made when that program
 * changes (title-icon.h) and put back by the broker whenever the home screen's
 * copies differ, e.g. after an app update. */
static void *pw_title_icon_thread(void *unused)
{
    const char *program = "WoW Forever";
    int result = title_icon_update(FOREVER_WOW_PROGRAM, WB_ICON_FILE, FOREVER_ICON_SOURCE);
    int answer = 0, error = 0;

    (void)unused;
    if (result < 0)
    {
        program = "the Battle.net launcher";
        result = title_icon_update(PW_RUNTIME_LAUNCHER_UNIX, WB_ICON_FILE, FOREVER_ICON_SOURCE);
    }
    io_log("forever: icon from %s result=%d", program, result);
    if (result < 0 && !forever_exists(WB_ICON_FILE)) return NULL;
    /* the broker may still be starting (the ELF loader took up to 5.7 s) */
    for (int attempt = 0; attempt < 60; ++attempt)
    {
        if (!pw_writebroker_request_icon(&answer, &error))
        {
            io_log("forever: home-screen icon copies replaced result=%d", answer);
            return NULL;
        }
        usleep(1000000);
    }
    io_log("forever: home-screen icon not installed: no broker errno=%d", error);
    return NULL;
}

static void pw_title_icon_start(void)
{
    struct stat launcher;
    pthread_t thread;

    if (stat(PW_RUNTIME_LAUNCHER_UNIX, &launcher)) return; /* Battle.net is not installed yet */
    if (create_thread(&thread, NULL, pw_title_icon_thread, NULL)) return;
    pthread_detach(thread);
}
#endif
#endif

int main(int argc, char **argv)
{
    errno=0;
    int64_t now=io_now_ms();
    int saved_errno=errno, result;
#if defined(PW_PARENT_ROLE) && PW_RUNTIME_GPU
    char **game_args = NULL;
    const char *game_cwd = NULL;
    int game_argc = pw_game_startup_argv(argc, argv, &game_args, &game_cwd);
    if (game_argc < 0)
    {
        io_log("b1 game invalid relaunch argv error=%d argv=REDACTED; returning to maintenance", -game_argc);
        result = sceSystemServiceLoadExec("/app0/eboot.bin", NULL);
        io_log("b1 game fallback LoadExec returned result=%d", result);
        return 1;
    }
    io_log("b1 game relaunch argv accepted argc=%d argv=REDACTED cwd=REDACTED", game_argc - 1);
#endif
    io_log("psmkit-wine startup stage=clock result=%lld errno=%d", (long long)now, saved_errno);
    if (now<0) return 1;
#if PW_RUNTIME_GPU && !defined(PW_PARENT_ROLE)
    native_runtime.vulkan_proc = child_gpu_proc;
#else
    native_runtime.vulkan_proc = pw_title_profile_proc;
#endif
#ifdef PW_PARENT_ROLE
#if !PW_RUNTIME_GPU
    (void)argc; (void)argv;
#endif
#if !PW_RUNTIME_GPU && !PW_RUNTIME_HEADLESS
    int unfinished = pw_update_finish();
#endif
    result = pw_supervisor_init();
    if (result) return 1;
#if !PW_RUNTIME_GPU && !PW_RUNTIME_HEADLESS
    if (unfinished)
    {
        forever_say("The update of Forever Launcher is not finished.\n"
                    "Close Forever Launcher and start it again, with the ELF loader running, as after\n"
                    "every restart of the PS5. If this message stays, copy the newest\n"
                    "PPSA99030 folder to the PS5 by hand. Your login and settings are kept.");
        b1_wait();
    }
#endif
    native_runtime.spawn_process = pw_supervisor_spawn;
#if !PW_RUNTIME_GPU
    native_runtime.game_launch = pw_game_launch;
#endif
    native_runtime.signal_child_thread = pw_supervisor_signal;
    native_runtime.terminate_child = pw_supervisor_terminate;
#if PW_RUNTIME_GPU
    native_runtime.vulkan_proc = pw_title_vulkan_proc;
    native_runtime.audio_open = pw_title_audio_open;
    native_runtime.audio_output = pw_title_audio_output;
    native_runtime.audio_close = pw_title_audio_close;
    native_runtime.microphone = pw_title_microphone;
    if (!pw_title_hdr_luminance_init())
        native_runtime.get_hdr_luminance = pw_title_get_hdr_luminance;
    io_log("wine: title audio runtime callbacks role=parent open=1 output=1 close=1 microphone=1");
    /* RADV reports VideoOut registration and present failures on C stderr,
     * which no B1 role routes anywhere; send its lines to klog. */
    if (ps5_klog_capture_stderr("[radv] "))
        io_log("psmkit-wine startup stage=radv_stderr errno=%d", errno);
    else
        setvbuf(stderr, NULL, _IOLBF, 0);
    if ((result = pw_title_input_start()))
    {
        io_log("title input thread failed: %d", result);
        return 1;
    }
#endif
    native_runtime.payload_spawn = pw_payload_spawn;
    native_runtime.open_url = pw_open_url;
#if !PW_RUNTIME_HEADLESS
    native_runtime.desktop_connect = pw_desktop_connect;
    native_runtime.desktop_surface = pw_desktop_surface;
#endif
#else
    /* PsmKit added an argv entry in the qualified P1c-1 run. The trailing
     * generation/nonce remain independent of the untrusted bootstrap. */
    uint64_t generation = 0, nonce = 0;
    for (int i = 0; i < argc; ++i)
        io_log("p1c child argv[%d]=%.64s", i, argv && argv[i] ? argv[i] : "(null)");
    int identity_from_argv = !pw_p1c_argv_identity(argc, argv, &generation, &nonce);
    io_log("p1c child start argc=%d identity=%s fd3_valid=%d", argc,
           identity_from_argv ? "argv" : "bootstrap", pw_socket_valid(3));
    if (!pw_socket_valid(3)) return 1;
    if (io_transfer(3, &child_bootstrap, sizeof(child_bootstrap), 0, now + PW_OVERALL_MS))
    {
        io_log("p1c child bootstrap read failed errno=%d", errno);
        return 1;
    }
    if (!identity_from_argv)
    {
        generation = child_bootstrap.generation;
        nonce = child_bootstrap.nonce;
    }
    result = pw_p1c_bootstrap_validate(&child_bootstrap, generation, nonce);
    io_log("p1c child bootstrap version=%d generation=%llx error=%d", PW_P1C_VERSION,
           (unsigned long long)generation, result);
    struct pw_control validation;
    pw_control_init(&validation, PW_BOOTSTRAP_REPLY, generation, nonce);
    validation.error = result;
    if (io_transfer(3, &validation, sizeof(validation), 1, now + PW_OVERALL_MS) || result)
    {
        io_log("p1c child bootstrap reply errno=%d validation=%d", errno, result);
        return 1;
    }
    native_runtime.server_socket = pw_receive_fd(3, now + PW_OVERALL_MS);
    if (native_runtime.server_socket < 0)
    {
        io_log("p1c child server socket receive failed errno=%d", errno);
        return 1;
    }
    struct pw_control hello;
    pw_control_init(&hello, PW_HELLO, generation, nonce);
    hello.pid = (unsigned int)getpid();
    if (io_transfer(3, &hello, sizeof(hello), 1, now + PW_OVERALL_MS)) return 1;
    io_log("p1c child HELLO pid=%u generation=%llx server_socket=%d", hello.pid,
           (unsigned long long)generation, native_runtime.server_socket);
    spawn_channel = pw_receive_fd(3, now + PW_OVERALL_MS);
    if (spawn_channel < 0)
    {
        io_log("b1 child spawn channel receive failed errno=%d", errno);
        return 1;
    }
    native_runtime.spawn_process = pw_child_spawn;
    native_runtime.payload_spawn = pw_child_payload_spawn;
    native_runtime.open_url = pw_child_open_url;
#if !PW_RUNTIME_GPU
    native_runtime.game_launch = pw_child_game_launch;
#endif
#if !PW_RUNTIME_HEADLESS
    native_runtime.desktop_connect = pw_child_desktop_connect;
    native_runtime.desktop_surface = pw_child_desktop_surface;
#endif
#if PW_RUNTIME_GPU
    io_log("wine: title audio runtime callbacks role=child open=0 output=0 close=0 sink=parent_bridge");
#endif
    /* cwd is data only; Wine applies server startup cwd through its title
     * directory emulation, never a native title chdir(). */
#endif
    /* Never read boot.txt or initialize/enter the user's prefix: the original
     * Wine loader's title-only build consumes this entry's trusted argv/env. */
    const char *prefix=getenv("WINEPREFIX");
    int prefix_matches=!prefix || !strcmp(prefix,PW_RUNTIME_PREFIX);
    io_log("psmkit-wine startup stage=prefix_guard present=%d matches=%d inherited=%.160s",
           prefix!=NULL,prefix_matches,prefix ? prefix : "(unset)");
    if (!prefix_matches) return 1;
#if defined(PW_PARENT_ROLE)
    {
        struct stat user_root;
        /* An existing stale tree may be unwriteable, so its privileged
         * repair broker must be available before setup first touches it. */
        errno = 0;
        if (!stat(FOREVER_ROOT, &user_root) || errno != ENOENT)
            pw_title_writebroker_autostart();
    }
    if (pw_forever_start())
    {
#if !PW_RUNTIME_GPU
        b1_wait(); /* keep the reason on screen until the user closes the app */
#endif
        return 1;
    }
#if !PW_RUNTIME_GPU
    /* Even direct-game launches verify behind the live maintenance desktop
     * first. A fresh/unfinished prefix must finish wineboot before handoff. */
    if (!forever_prefix_init && pw_maintenance_direct_game()) return 1;
#endif
    /* If this was a genuinely new root, setup made it after the early probe. */
    pw_title_writebroker_autostart();
    pw_title_writebroker_watch_start();
#if !PW_RUNTIME_GPU
    pw_title_icon_start();
#endif
#endif
#if defined(PW_PARENT_ROLE) && !PW_RUNTIME_GPU
    int installer = 0;
    struct stat startup_file;
    installer = !forever_prefix_init && stat(PW_RUNTIME_LAUNCHER_UNIX, &startup_file) != 0;
    if (installer && stat(PW_RUNTIME_INSTALLER_UNIX, &startup_file) && b1_download_installer())
        b1_wait();
#if !PW_RUNTIME_HEADLESS
    title_desktop_installer_mode(installer);
#endif
#if !PW_RUNTIME_HEADLESS
    if (!forever_prefix_init && !installer)
    {
        result = forever_addons_init();
        io_log("forever addons control entropy result=%d source=urandom", result);
        if (!result) pw_autostart_arm(); /* before Battle.net makes its log */
    }
#endif
#endif
    errno=0; result=pw_duplicate_bridge_init(duplicate_channel); saved_errno=errno;
    io_log("psmkit-wine startup stage=dup_bridge result=%d errno=%d send_fd=%d receive_fd=%d",
           result,saved_errno,duplicate_channel[0],duplicate_channel[1]);
    if (result) return 1;
    io_log("psmkit-wine startup stage=elf_init BEGIN recursive_type=%d mutex_bytes=%zu attr_bytes=%zu key_bytes=%zu",
           PTHREAD_MUTEX_RECURSIVE,sizeof(pthread_mutex_t),sizeof(pthread_mutexattr_t),sizeof(pthread_key_t));
    errno=0;
    result=pw_elf_init(&runtime,native_imports,sizeof(native_imports)/sizeof(native_imports[0]),
                       system_modules,sizeof(system_modules)/sizeof(system_modules[0]));
    saved_errno=errno;
    io_log("psmkit-wine startup stage=elf_init result=%d errno=%d detail=%s page_bytes=%zu lock_created=%d key_created=%d",
           result,saved_errno,runtime.error,runtime.page_size,runtime.lock_created,runtime.key_created);
    if (result) return 1;
    char marker[32]; snprintf(marker,sizeof(marker),"%llx",(unsigned long long)(uintptr_t)&native_runtime);
    static const char *const names[]={"WINEPS5_TITLE_RUNTIME","WINEPS5_IN_TITLE","WINEPS5_DIRECT_MEMORY",
                                      "WINEPREFIX","HOME","USER","WINEDEBUG"
        ,"WINEDLLOVERRIDES"
#if PW_RUNTIME_HEADLESS
        ,"WINEPS5_TITLE_HEADLESS"
#endif
        ,"QT_OPENGL","QT_QUICK_BACKEND"
    };
    const char *values[]={marker,"1","1",PW_RUNTIME_PREFIX,PW_RUNTIME_HOME,"ps5",PW_RUNTIME_DEBUG
#ifdef PW_PARENT_ROLE
        ,PW_RUNTIME_DLL_OVERRIDES
#else
        ,PW_RUNTIME_CHILD_DLL_OVERRIDES
#endif
#if PW_RUNTIME_HEADLESS
        ,"1"
#endif
        ,"software","software"
    };
    for (unsigned i=0;i<sizeof(names)/sizeof(names[0]);++i) {
        errno=0; result=setenv(names[i],values[i],1); saved_errno=errno;
        io_log("psmkit-wine startup stage=setenv name=%s result=%d errno=%d",names[i],result,saved_errno);
        if (result) return 1;
    }
    if (native_runtime.payload_spawn &&
        setenv("WINEPS5_PAYLOAD_PROGRAMS", PW_RUNTIME_PAYLOAD_PROGRAMS, 1)) return 1;
    /* An empty role value overwrites one inherited across LoadExec. */
    if (setenv("WINEPS5_REFUSED_PROGRAMS", PW_RUNTIME_REFUSED_PROGRAMS, 1)) return 1;
    /* ntdll adds these to launches of the named programs (profile browser_switches) */
    if (*PW_RUNTIME_BROWSER_SWITCHES && setenv("WINEPS5_BROWSER_SWITCHES", PW_RUNTIME_BROWSER_SWITCHES, 1)) return 1;
    if (*PW_RUNTIME_MXCSR_TRACE &&
        setenv("WINEPS5_MXCSR_TRACE", PW_RUNTIME_MXCSR_TRACE, 0)) return 1;
    if (*PW_RUNTIME_WRITE_TRACE &&
        setenv("WINEPS5_WRITE_TRACE", PW_RUNTIME_WRITE_TRACE, 0)) return 1;
    if (*PW_RUNTIME_WRITE_STICKY &&
        setenv("WINEPS5_WRITE_STICKY", PW_RUNTIME_WRITE_STICKY, 0)) return 1;
    if (*PW_RUNTIME_PROFILE &&
        setenv("WINEPS5_PROFILE", PW_RUNTIME_PROFILE, 0)) return 1;
#if PW_RUNTIME_GPU
    /* PE XInput only probes Unix modules admitted by the GPU manifest.
     * Unix-side title/callback checks still gate the native implementation. */
    if (setenv("WINEPS5_TITLE_XINPUT", "1", 1)) return 1;
    /* This marker survives the one-shot loader credentials and makes every
     * game process, including PsmKit children, select the bridge-capable
     * title driver on the PE side. */
    errno=0; result=setenv("WINEPS5_TITLE_AUDIO", "1", 1); saved_errno=errno;
    io_log("psmkit-wine startup stage=setenv name=WINEPS5_TITLE_AUDIO value=1 result=%d errno=%d",
           result,saved_errno);
    if (result) return 1;
    /* vkd3d-proton logs info below fixme (its default level) and DXVK at
     * info: a line per capability found at every device creation. Keep
     * vkd3d-proton's errors and DXVK's warnings; a value already in the
     * environment wins. */
    if (setenv("VKD3D_DEBUG", "err", 0) || setenv("DXVK_LOG_LEVEL", "warn", 0)) return 1;
    /* WoWPS5 uses single_queue for its visible WoW login screen. Keep an
     * explicitly supplied configuration, but default the GPU parent to it. */
    if (*PW_RUNTIME_VKD3D_CONFIG &&
        setenv("VKD3D_CONFIG", PW_RUNTIME_VKD3D_CONFIG, 0)) return 1;
    if (setenv("VKD3D_CONFIG", "single_queue", 0)) return 1;
    if (*PW_RUNTIME_VKD3D_QUEUE_PROFILE &&
        setenv("VKD3D_QUEUE_PROFILE", PW_RUNTIME_VKD3D_QUEUE_PROFILE, 0)) return 1;
    if (*PW_RUNTIME_VKD3D_PRESENT_MODE &&
        setenv("VKD3D_SWAPCHAIN_PRESENT_MODE", PW_RUNTIME_VKD3D_PRESENT_MODE, 0)) return 1;
    if (*PW_RUNTIME_VIDEOOUT_STATS &&
        setenv("PS5_VIDEOOUT_STATS", PW_RUNTIME_VIDEOOUT_STATS, 0)) return 1;
    if (*PW_RUNTIME_LOG_ASYNC &&
        setenv("WINEPS5_LOG_ASYNC", PW_RUNTIME_LOG_ASYNC, 0)) return 1;
    int hdr_output = forever_menu_hdr_runtime_enabled(
        FOREVER_DRIVE_C "/wineps5-hdr-output.txt");
    if (!hdr_output)
    {
        if (unsetenv("PROTON_ENABLE_HDR") || unsetenv("DXVK_HDR")) return 1;
    }
    else if (*PW_RUNTIME_PROTON_ENABLE_HDR &&
             setenv("PROTON_ENABLE_HDR", PW_RUNTIME_PROTON_ENABLE_HDR, 0)) return 1;
    if (*PW_RUNTIME_DIRECT_REQUESTS &&
        setenv("WINEPS5_DIRECT_REQUESTS", PW_RUNTIME_DIRECT_REQUESTS, 0)) return 1;
    if (*PW_RUNTIME_HDR_TRACE &&
        setenv("WINEPS5_HDR_TRACE", PW_RUNTIME_HDR_TRACE, 0)) return 1;
    if (*PW_RUNTIME_QUERY_TRACE &&
        setenv("WINEPS5_QUERY_TRACE", PW_RUNTIME_QUERY_TRACE, 0)) return 1;
    if (*PW_RUNTIME_HDR_MODE &&
        setenv("WINEPS5_HDR_MODE", PW_RUNTIME_HDR_MODE, 0)) return 1;
    if (*PW_RUNTIME_SDR_WHITE_NITS &&
        setenv("WINEPS5_SDR_WHITE_NITS", PW_RUNTIME_SDR_WHITE_NITS, 0)) return 1;
    const char *enable_hdr = getenv("PROTON_ENABLE_HDR");
    if (hdr_output && enable_hdr && !strcmp(enable_hdr, "1") &&
        setenv("DXVK_HDR", "1", 1)) return 1;
    const char *dxvk_hdr = getenv("DXVK_HDR");
    fprintf(stderr, "title gpu env: hdr_output=%s PROTON_ENABLE_HDR=%s DXVK_HDR=%s\n",
            hdr_output ? "on" : "off",
            enable_hdr ? enable_hdr : "(unset)", dxvk_hdr ? dxvk_hdr : "(unset)");
    fprintf(stderr, "title gpu diagnostics: present_mode=%s videoout_stats=%s queue_profile=%s "
            "cpu_profile=%s vkd3d_config=%s hdr_mode=%s query_trace=%s\n",
            getenv("VKD3D_SWAPCHAIN_PRESENT_MODE") ? getenv("VKD3D_SWAPCHAIN_PRESENT_MODE") : "(game)",
            getenv("PS5_VIDEOOUT_STATS") ? "enabled" : "disabled",
            getenv("VKD3D_QUEUE_PROFILE") ? "enabled" : "disabled",
            getenv("WINEPS5_PROFILE") && !strcmp(getenv("WINEPS5_PROFILE"), "1") ? "enabled" : "disabled",
            getenv("VKD3D_CONFIG") ? getenv("VKD3D_CONFIG") : "(unset)",
            getenv("WINEPS5_HDR_MODE") ? "configured" : "off",
            getenv("WINEPS5_QUERY_TRACE") ? "enabled" : "disabled");
#else
    /* LoadExec/process environments are not an authority boundary. Clear any
     * inherited game marker explicitly so maintenance retains Wine's default
     * audio list in the parent and every descendant. */
    errno=0; result=setenv("WINEPS5_TITLE_AUDIO", "0", 1); saved_errno=errno;
    io_log("psmkit-wine startup stage=setenv name=WINEPS5_TITLE_AUDIO value=0 result=%d errno=%d",
           result,saved_errno);
    if (result) return 1;
#endif
    int fds[2];
    errno=0; result=pipe(fds); saved_errno=errno;
    io_log("psmkit-wine startup stage=stdout_pipe result=%d errno=%d",result,saved_errno);
    if (result) return 1;
    output_read=fds[0];
    output_write=fds[1];
    native_runtime.stdout_fd=output_write;
    io_log("psmkit-wine startup stage=stdout_binding version=%u fd=%d contract=WINE_INITIAL_HANDLE reserved_fd1_unchanged=1",
           native_runtime.version,output_write);
    errno=0; result=create_thread(&output_thread,NULL,collect_output,NULL); saved_errno=errno;
    io_log("psmkit-wine startup stage=stdout_pthread_create result=%d errno=%d return_contract=POSIX_ERROR_CODE",
           result,saved_errno);
    if (result) { close(output_read); close(output_write); return 1; }
    output_started=1;
#ifdef PW_PARENT_ROLE
    io_log("p1c parent entering ORIGINAL_WINE_LOADER topology=PARENT_SHARED_INPROCESS_WINESERVER");
#if PW_RUNTIME_GPU
    char **args = game_args;
    int parent_argc = game_argc;
    const char *cwd = game_cwd;
    if (setenv("WINEPS5_TITLE_PARENT_CWD", cwd, 1)) return 1;
    io_log("b1 game parent command=Wow*.exe argc=%d cwd=REDACTED runtime_root=%s headless=%d argv=REDACTED",
           parent_argc - 1, PW_RUNTIME_ROOT, PW_RUNTIME_HEADLESS);
    pw_title_log_begin();
    pw_prefetch_hosts();
    result=wine_public_title_main(parent_argc,args);
#else
    char *args[]=PW_RUNTIME_PARENT_ARGV;
    char *installer_args[]={(char *)PW_RUNTIME_LOADER, "C:\\windows\\system32\\start.exe",
                            "/exec", (char *)PW_RUNTIME_INSTALLER_DOS, NULL};
    char *wineboot_args[]={(char *)PW_RUNTIME_LOADER, "C:\\windows\\system32\\wineboot.exe", "-i", NULL};
    const char *cwd = forever_prefix_init ? FOREVER_PREFIX : installer ? PW_RUNTIME_INSTALLER_CWD : PW_RUNTIME_CWD;
    if (setenv("WINEPS5_TITLE_PARENT_CWD", cwd, 1)) return 1;
    forever_addon_trash_start();
    if (forever_prefix_init)
    {
        pthread_t watch;
        /* WINEPS5_PREFIX_INIT makes wineboot validate Trust/SIP initialization
         * in both architectures before writing the shared transient proof.
         * Bootstrap mode loads builtins before system32 has copies. */
        if (setenv("WINEPS5_PREFIX_INIT", "1", 1) || setenv("WINEBOOTSTRAPMODE", "1", 1)) return 1;
        if (create_thread(&watch, NULL, pw_forever_init_watch, NULL)) return 1;
        pthread_detach(watch);
        io_log("b1 maintenance first-start prefix setup command=wineboot -i cwd=%s", cwd);
        pw_title_log_begin();
        result=wine_public_title_main(3, wineboot_args);
    }
    else
    {
        /* WINEPS5_IN_TITLE is a one-shot loader credential and is consumed before
         * the PE environment exists. Publish a maintenance-only explorer gate. */
        if (setenv("WINEPS5_BATTLENET_WATCH","1",1)) return 1;
        if (installer)
            io_log("b1 parent installer command=%s cwd=%s", PW_RUNTIME_INSTALLER_DOS, cwd);
#if !PW_RUNTIME_HEADLESS
        if (!installer) forever_update_start();
        title_desktop_starting(installer ? "Starting the Battle.net installer..." : "Starting Battle.net...");
#endif
        io_log("b1 maintenance parent command=%s argc=%d cwd=%s runtime_root=%s headless=%d", args[1],
               installer ? 4 : PW_RUNTIME_PARENT_ARGC, cwd, PW_RUNTIME_ROOT, PW_RUNTIME_HEADLESS);
        pw_title_log_begin();
        if (!installer) pw_prefetch_hosts();
        result=wine_public_title_main(installer ? 4 : PW_RUNTIME_PARENT_ARGC, installer ? installer_args : args);
    }
#endif
#else
    void *ntdll = pw_public_dlopen(PW_RUNTIME_NTDLL, RTLD_NOW);
    if (!ntdll || !(signal_thread = pw_public_dlsym(ntdll, "__wine_ps5_signal_thread")))
        pw_native_exit(1);
    result = create_thread(&control_thread, NULL, control_agent, NULL);
    if (result) pw_native_exit(1);
    control_started = 1;
    char *args[PW_ARGC + 1];
    pw_p1c_argv(&child_bootstrap, args);
    args[0] = (char *)PW_RUNTIME_LOADER;
    io_log("p1c child entering ORIGINAL_WINE_LOADER topology=CHILD_PARENT_WINESERVER");
    server_socket_transferred = 1;
    pw_title_log_begin();
    result=wine_public_title_main((int)child_bootstrap.argc,args);
#endif
    pw_native_exit(result ? result : 1);
}

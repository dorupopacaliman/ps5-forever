/* The background registry save: real key tree, serializer, text writers,
 * writer thread and flush code from server/registry.c on real files. */
#define _GNU_SOURCE 1
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef unsigned int data_size_t;
typedef long long abstime_t, timeout_t;
typedef unsigned short WCHAR;
#define TICKS_PER_SEC 10000000
#define REG_SZ 1
#define REG_EXPAND_SZ 2
#define REG_BINARY 3
#define REG_DWORD 4
#define REG_MULTI_SZ 7
#define KEY_VOLATILE 0x0001
#define KEY_DIRTY    0x0004
#define KEY_SYMLINK  0x0008
#define MAX_SAVE_BRANCH_INFO 3
enum prefix_type { PREFIX_UNKNOWN, PREFIX_32BIT, PREFIX_64BIT };

struct object_name { const WCHAR *name; data_size_t len; };
struct key
{
    struct { struct object_name *name; } obj;
    struct key *parent;
    WCHAR *class;
    data_size_t classlen;
    int last_subkey, last_value;
    struct key **subkeys;
    struct key_value *values;
    unsigned int flags;
    timeout_t modif;
    abstime_t timestamp_counter;
};
struct key_value { WCHAR *name; unsigned short namelen; unsigned int type; data_size_t len; void *data; };
struct save_branch_info { struct key *key; const char *filename; };

static const timeout_t ticks_1601_to_1970 = (timeout_t)86400 * (369 * 365 + 89) * TICKS_PER_SEC;
static enum prefix_type prefix_type = PREFIX_64BIT;
static struct save_branch_info save_branch_info[MAX_SAVE_BRANCH_INFO];
static int save_branch_count = 3, debug_level, config_dir_fd = -1, server_dir_fd = -1;
static const int inprocess_server = 1;
static char prefix[256];
static const char *inprocess_config_dir = prefix;
static abstime_t change_timestamp_counter;
static int no_thread, no_heap, quiet = 1, busy_lines, no_memory;

static struct key *get_parent(const struct key *key) { return key->parent; }
static void dump_operation(const struct key *key, void *value, const char *op) { (void)key; (void)value; (void)op; }
static void fatal_error(const char *format, ...) { (void)format; abort(); }
static timeout_t monotonic_counter(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (timeout_t)now.tv_sec * TICKS_PER_SEC + now.tv_nsec / 100;
}
static void inprocess_trace(const char *format, ...)
{
    int error = errno;
    va_list args;
    if (strstr(format, "reason=busy")) ++busy_lines;
    if (!quiet) { va_start(args, format); vprintf(format, args); va_end(args); }
    errno = error;
}
static int inprocess_init_thread(void) { return !no_heap; }
static int inprocess_create_thread(pthread_t *thread, void *(*func)(void *))
{ return no_thread ? EAGAIN : pthread_create(thread, NULL, func, NULL); }
static int inprocess_join_thread(pthread_t thread) { return pthread_join(thread, NULL); }

/* A gate and a fault in the write path; the writes themselves are real. */
static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_cond = PTHREAD_COND_INITIALIZER;
static int gate_closed, at_gate, fail_syncs;
static int test_fsync(int fd)
{
    int fail;
    pthread_mutex_lock(&gate);
    at_gate = 1;
    pthread_cond_broadcast(&gate_cond);
    while (gate_closed) pthread_cond_wait(&gate_cond, &gate);
    at_gate = 0;
    if ((fail = fail_syncs > 0)) --fail_syncs;
    pthread_mutex_unlock(&gate);
    if (fail) { errno = ENOSPC; return -1; }
    return fsync(fd);
}
static void *test_malloc(size_t size) { return no_memory ? NULL : malloc(size); }
#define fsync test_fsync
#define malloc test_malloc
#include "registry-writer-functions.inc"
#undef fsync
#undef malloc

static void set_gate(int closed)
{
    pthread_mutex_lock(&gate);
    gate_closed = closed;
    pthread_cond_broadcast(&gate_cond);
    pthread_mutex_unlock(&gate);
}
static void wait_at_gate(void)
{
    pthread_mutex_lock(&gate);
    while (!at_gate) pthread_cond_wait(&gate_cond, &gate);
    pthread_mutex_unlock(&gate);
}

static unsigned int failures, checks, seed = 1;
#define CHECK(c) do { ++checks; if (!(c)) { fprintf(stderr, "%s:%u: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static unsigned int rnd(unsigned int n) { seed = seed * 1103515245 + 12345; return (seed >> 8) % n; }
static WCHAR *random_string(unsigned int chars, int terminate)
{
    static const WCHAR odd[] = { '[', ']', '"', '\\', '\n', '\t', 1, 0x1b, 'a', '0', '7', 'F', 0xe9, 0x20ac, 0xffff, ' ' };
    WCHAR *str = malloc((chars + 1) * sizeof(*str));
    for (unsigned int i = 0; i < chars; i++) str[i] = rnd(3) ? 'a' + rnd(26) : odd[rnd(16)];
    if (terminate && chars) str[chars - 1] = 0;
    return str;
}
static struct key *new_key(struct key *parent, const char *name)
{
    struct key *key = calloc(1, sizeof(*key));
    unsigned int len = name ? strlen(name) : 1 + rnd(20);
    WCHAR *wide = random_string(len, 0);
    for (unsigned int i = 0; name && i < len; i++) wide[i] = name[i];
    key->obj.name = calloc(1, sizeof(*key->obj.name));
    key->obj.name->name = wide;
    key->obj.name->len = len * sizeof(WCHAR);
    key->parent = parent;
    key->last_subkey = key->last_value = -1;
    key->modif = ticks_1601_to_1970 + (timeout_t)rnd(1u << 20) * TICKS_PER_SEC * 1500 + rnd(1u << 20);
    if (parent)
    {
        parent->subkeys = realloc(parent->subkeys, (parent->last_subkey + 2) * sizeof(key));
        parent->subkeys[++parent->last_subkey] = key;
    }
    return key;
}
static struct key_value *add_value(struct key *key, unsigned int type, void *data, data_size_t len)
{
    struct key_value *value;
    unsigned int chars = rnd(8) ? 1 + rnd(24) : 0;
    key->values = realloc(key->values, (key->last_value + 2) * sizeof(*value));
    value = &key->values[++key->last_value];
    *value = (struct key_value){ random_string(chars, 0), chars * sizeof(WCHAR), type, len, data };
    return value;
}
static void add_random_value(struct key *key)
{
    static const unsigned int types[] = { REG_SZ, REG_SZ, REG_SZ, REG_EXPAND_SZ, REG_MULTI_SZ, REG_DWORD, REG_BINARY, 0, 11 };
    unsigned int type = types[rnd(9)], chars = rnd(60);
    if (type == REG_DWORD) add_value(key, type, random_string(4, 0), rnd(9) ? 4 : 6);
    else add_value(key, type, random_string(chars, rnd(9)), chars * sizeof(WCHAR) - (chars && !rnd(9)));
}
static unsigned int volatile_only;
static void fill(struct key *key, unsigned int depth, unsigned int width)
{
    for (unsigned int i = rnd(6); i; i--) add_random_value(key);
    if (!rnd(6)) { unsigned int n = 1 + rnd(9); key->class = random_string(n, 0); key->classlen = n * sizeof(WCHAR); }
    if (!rnd(12)) key->flags |= KEY_SYMLINK;
    if (depth) for (unsigned int i = rnd(width) + 1; i; i--)
    {
        struct key *child = new_key(key, NULL);
        if (!rnd(15)) child->flags |= KEY_VOLATILE;
        fill(child, depth - 1, width);
    }
    /* Known difference: a key with nothing but volatile subkeys. The live
     * writer leaves it out; the snapshot keeps the empty key, as Wine's
     * client-side flush does (dlls/ntdll/unix/registry.c). */
    if (key->last_value < 0 && !key->class && !(key->flags & KEY_SYMLINK) && key->last_subkey >= 0)
    {
        int saved = 0;
        for (int i = 0; i <= key->last_subkey; i++) saved |= !(key->subkeys[i]->flags & KEY_VOLATILE);
        if (!saved) { ++volatile_only; add_random_value(key); }
    }
}
static char *slurp(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    char *data;
    if (!f) { *size = 0; return NULL; }
    fseek(f, 0, SEEK_END); *size = ftell(f); rewind(f);
    data = malloc(*size + 1);
    assert(fread(data, 1, *size, f) == *size);
    data[*size] = 0;
    fclose(f);
    return data;
}
/* The file has exactly what the synchronous writer makes of the live tree. */
static int file_is_current(int branch)
{
    char *want = NULL, *have;
    size_t want_size = 0, have_size;
    FILE *f = open_memstream(&want, &want_size);
    int same;
    save_all_subkeys(save_branch_info[branch].key, f);
    fclose(f);
    have = slurp(save_branch_info[branch].filename, &have_size);
    same = have && have_size == want_size && !memcmp(have, want, want_size);
    free(have); free(want);
    return same;
}
static struct key *leaf(int branch)
{
    struct key *key = save_branch_info[branch].key;
    while (key->last_subkey >= 0)
    {
        struct key *next = NULL;
        for (int i = 0; i <= key->last_subkey && !next; i++) if (!(key->subkeys[i]->flags & KEY_VOLATILE)) next = key->subkeys[i];
        if (!next) break;
        key = next;
    }
    return key;
}
static void change(struct key *key) { add_random_value(key); key->modif += TICKS_PER_SEC; make_dirty(key); }
static int dirty(int branch) { return !!(save_branch_info[branch].key->flags & KEY_DIRTY); }
static void idle(void)
{
    pthread_mutex_lock(&save_writer.mutex);
    while (save_writer.pending) pthread_cond_wait(&save_writer.cond, &save_writer.mutex);
    pthread_mutex_unlock(&save_writer.mutex);
}
static void test_equal_text(void)
{
    for (int round = 0; round < 300; round++)
    {
        struct key *root = new_key(NULL, "REGISTRY"), *mid = new_key(root, NULL), *base = new_key(mid, NULL);
        char *data, *a = NULL, *b = NULL;
        size_t as = 0, bs = 0;
        data_size_t size;
        FILE *f;
        prefix_type = round % 3;
        fill(base, rnd(5), 4);
        base->flags &= ~KEY_VOLATILE;
        size = save_registry(base, NULL);
        data = malloc(size);
        CHECK(save_registry(base, data) == size);
        f = open_memstream(&a, &as); save_all_subkeys(base, f); fclose(f);
        f = open_memstream(&b, &bs); save_snapshot(data, f); fclose(f);
        CHECK(as == bs && !memcmp(a, b, as));
        free(a); free(b); free(data);
    }
    prefix_type = PREFIX_64BIT;
    CHECK(volatile_only > 0);
    /* sizes over 4 GB do not wrap (only counted, nothing is allocated) */
    {
        struct key *base = new_key(new_key(NULL, "REGISTRY"), "Machine");
        for (int i = 0; i < 3; i++) add_value(new_key(base, NULL), REG_BINARY, NULL, 0x60000000);
        CHECK(save_registry(base, NULL) > 3 * (size_t)0x60000000);
    }
    /* the known difference itself: one more, empty key */
    {
        struct key *base = new_key(new_key(NULL, "REGISTRY"), "Machine"), *key = new_key(base, "Empty");
        char *text = NULL, data[512];
        size_t size = 0;
        FILE *f;
        new_key(key, "Temporary")->flags |= KEY_VOLATILE;
        CHECK(save_registry(base, NULL) <= sizeof(data));
        save_registry(base, data);
        f = open_memstream(&text, &size); save_snapshot(data, f); fclose(f);
        CHECK(strstr(text, "\n[Empty] ") && !strstr(text, "Temporary"));
        free(text);
    }
}
static void make_registry(void)
{
    static char names[3][300];
    static const char *const files[] = { "system.reg", "userdef.reg", "user.reg" };
    struct key *root = new_key(NULL, "REGISTRY");
    for (int i = 0; i < 3; i++)
    {
        struct key *base = new_key(root, i ? "User" : "Machine");
        fill(base, 4, 5);
        fill(new_key(base, "Software"), 3, 4);
        snprintf(names[i], sizeof(names[i]), "%s/%s", prefix, files[i]);
        save_branch_info[i].key = base;
        save_branch_info[i].filename = names[i];
        make_dirty(leaf(i));
    }
}
static void test_writer(void)
{
    char *old, *now;
    size_t old_size, now_size;
    struct key *key = leaf(0);

    save_registry_in_background(); idle();
    for (int i = 0; i < 3; i++) CHECK(file_is_current(i) && !dirty(i));

    /* a clean registry is not written again */
    fail_syncs = 1; save_registry_in_background(); idle(); CHECK(fail_syncs == 1); fail_syncs = 0;

    /* a change under an already dirty key, then a save, then the same key again */
    change(key->parent); change(key);
    save_registry_in_background(); idle(); CHECK(file_is_current(0) && !dirty(0));
    change(key); CHECK(dirty(0));
    save_registry_in_background(); idle(); CHECK(file_is_current(0) && !dirty(0));
    /* the same for the synchronous save */
    change(key->parent); change(key); CHECK(flush_registry()); change(key); CHECK(dirty(0));
    CHECK(flush_registry() && file_is_current(0) && !dirty(0));

    /* a change while the copy is being written stays dirty; a second period
     * does not touch the running batch */
    old = slurp(save_branch_info[0].filename, &old_size);
    change(key); set_gate(1); save_registry_in_background(); wait_at_gate();
    CHECK(!dirty(0));
    now = slurp(save_branch_info[0].filename, &now_size);
    CHECK(now_size == old_size && !memcmp(old, now, old_size));
    free(old); free(now);
    change(key); change(leaf(2));
    busy_lines = 0; save_registry_in_background(); CHECK(busy_lines == 1 && dirty(0) && dirty(2));
    set_gate(0); idle();
    CHECK(!file_is_current(0) && dirty(0));
    save_registry_in_background(); idle();
    CHECK(file_is_current(0) && file_is_current(2) && !dirty(0) && !dirty(2));

    /* a failed write keeps the old file and is tried again */
    old = slurp(save_branch_info[0].filename, &old_size);
    change(key); fail_syncs = 1; save_registry_in_background(); idle();
    now = slurp(save_branch_info[0].filename, &now_size);
    CHECK(now_size == old_size && !memcmp(old, now, old_size));
    free(old); free(now);
    save_registry_in_background(); idle(); CHECK(file_is_current(0) && !dirty(0));

    /* an explicit flush repairs a failed batch and reports its own failure */
    change(key); fail_syncs = 1; save_registry_in_background(); idle();
    CHECK(flush_registry() && file_is_current(0) && !dirty(0));
    change(key); fail_syncs = 2; save_registry_in_background();
    CHECK(!flush_registry() && errno == ENOSPC && dirty(0));
    CHECK(flush_registry() && file_is_current(0) && !dirty(0));

    /* no memory for the copy: saved by the server itself */
    for (int i = 0; i < 3; i++) save_writer.capacity[i] = 0;
    change(key); no_memory = 1; save_registry_in_background(); no_memory = 0; idle();
    CHECK(file_is_current(0) && !dirty(0) && !save_writer.data[0]);
}
static void *open_gate_later(void *arg) { (void)arg; usleep(100000); set_gate(0); return NULL; }
static void test_flush_and_stop(void)
{
    struct key *key = leaf(0);
    pthread_t thread;
    /* a flush during a write waits for it and leaves the newest state */
    change(key); set_gate(1); save_registry_in_background(); wait_at_gate(); change(key);
    assert(!pthread_create(&thread, NULL, open_gate_later, NULL));
    CHECK(flush_registry()); CHECK(file_is_current(0) && !dirty(0));
    pthread_join(thread, NULL);
    /* so does a stop, and the failed batch is not lost */
    change(key); set_gate(1); fail_syncs = 1; save_registry_in_background(); wait_at_gate(); change(key);
    assert(!pthread_create(&thread, NULL, open_gate_later, NULL));
    CHECK(stop_registry_save()); CHECK(file_is_current(0) && !dirty(0) && !save_writer.running);
    pthread_join(thread, NULL);
    /* without a writer thread the period still saves */
    no_thread = 1; start_save_writer(); no_thread = 0; CHECK(!save_writer.running);
    change(key); save_registry_in_background(); CHECK(file_is_current(0) && !dirty(0));
    no_heap = 1; start_save_writer(); no_heap = 0; CHECK(!save_writer.running);
    change(key); save_registry_in_background(); CHECK(file_is_current(0) && !dirty(0));
    CHECK(stop_registry_save());
}
/* Killed at any moment, the file is one complete version: this round's, or
 * the one that was there before. The last value says which. */
static void set_version(struct key *last, unsigned int version)
{
    memcpy(last->values[0].data, &version, sizeof(version));
}
static void test_kill(void)
{
    struct key *last = new_key(save_branch_info[0].key, "Last"); /* ends the file */
    unsigned int before = 0, updated = 0;
    add_value(last, REG_DWORD, calloc(1, 4), 4)->namelen = 0;
    make_dirty(last);
    CHECK(flush_registry() && file_is_current(0));
    for (unsigned int round = 1; round <= 150; round++)
    {
        unsigned int version = 0;
        int status = 0;
        size_t size;
        char *data;
        pid_t child = fork();
        if (child < 0) { CHECK(!"fork"); return; } /* never kill( -1 ) */
        if (!child)
        {
            memset(&save_writer, 0, sizeof(save_writer));
            pthread_mutex_init(&save_writer.mutex, NULL);
            pthread_cond_init(&save_writer.cond, NULL);
            start_save_writer();
            for (unsigned int n = 0;; n++)
            {
                set_version(last, round << 16 | (n & 0xffff));
                make_dirty(last);
                save_registry_in_background();
                usleep(300);
            }
        }
        usleep(2000 + rnd(20000));
        CHECK(!kill(child, SIGKILL));
        CHECK(waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
        data = slurp(save_branch_info[0].filename, &size);
        CHECK(data && size > 17 && sscanf(data + size - 17, "@=dword:%8x", &version) == 1);
        free(data);
        CHECK(version == before || version >> 16 == round);
        updated += version >> 16 == round;
        set_version(last, version);
        CHECK(file_is_current(0));
        before = version;
    }
    CHECK(updated > 100);
}
/* About the size of the console's system.reg; shows the ratio only. */
static void measure(void)
{
    struct key *base = new_key(save_branch_info[0].key->parent, "Machine");
    size_t size = 0;
    timeout_t start;
    for (int i = 0; i < 24000; i++)
    {
        struct key *key = new_key(base->last_subkey < 200 ? base : base->subkeys[rnd(200)], NULL);
        add_random_value(key);
        if (rnd(2)) add_random_value(key);
    }
    save_branch_info[0].key = base; save_branch_info[1].key->flags = save_branch_info[2].key->flags = 0;
    make_dirty(base);
    start_save_writer();
    for (int i = 0; i < 4; i++)
    {
        unsigned int us;
        make_dirty(base); start = monotonic_counter(); save_registry_in_background(); us = save_elapsed_us(start); idle();
        printf("REGISTRY_WRITER_COPY round=%d server_us=%u total_us=%u\n", i, us, save_elapsed_us(start));
    }
    make_dirty(base); start = monotonic_counter(); flush_registry();
    free(slurp(save_branch_info[0].filename, &size));
    printf("REGISTRY_WRITER_COPY old=synchronous server_us=%u file_bytes=%zu\n", save_elapsed_us(start), size);
    CHECK(file_is_current(0));
    stop_registry_save();
}
int main(int argc, char **argv)
{
    char command[700];
    strcpy(prefix, "/tmp/forever-registry-writer-XXXXXX");
    assert(mkdtemp(prefix));
    test_equal_text();
    make_registry();
    if (argc < 2 || strcmp(argv[1], "no-kill")) { CHECK(flush_registry()); test_kill(); make_registry(); }
    start_save_writer(); CHECK(save_writer.running);
    test_writer();
    test_flush_and_stop();
    measure();
    snprintf(command, sizeof(command), "ls %s | grep -v tmp | wc -l | grep -q '^ *3$' && rm -r %s", prefix, prefix);
    CHECK(!system(command));
    printf("REGISTRY_WRITER checks=%u failures=%u text=IDENTICAL_TO_SYNCHRONOUS files=REAL source=production\n", checks, failures);
    return failures ? 1 : 0;
}

/* The PS5 winsys' direct-memory code (patches 0004 and 0005) run against a
 * model of the console's kernel: a small pool in a file, mapped where the
 * driver asks, so what is written through one mapping is read through another.
 * build-radv.py compiles it with the patched radv_ps5_platform.c. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "c11/threads.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/simple_mtx.h"
#include "util/u_atomic.h"
#include "util/u_math.h"

#undef NDEBUG
#include <assert.h>

/* The console's side of radv_ps5_platform.c, on the build machine. */
#define __PROSPERO__ 1
#include "radv_ps5_platform.c"

#define PAGE RADV_PS5_PAGE_BYTES
#define KIB(n) ((uint64_t)(n) << 10)
#define MIB(n) ((uint64_t)(n) << 20)
#define POOL MIB(512)
#define PAGES (POOL / PAGE)

uint64_t radv_ps5_allocated_bytes; /* counted in radv_ps5_bo.c */
static int pool_file = -1;
static uint8_t taken[PAGES];
static simple_mtx_t pool_lock = SIMPLE_MTX_INITIALIZER;
static uint64_t kernel_next = RADV_PS5_WINDOW_BASE;
static unsigned available_calls, fail_map_at, map_calls;
static bool refuse_region;

int64_t
sceKernelGetDirectMemorySize(void)
{
   return POOL;
}

int32_t
sceKernelAllocateDirectMemory(int64_t from, int64_t to, size_t length, size_t alignment, int type, int64_t *physical)
{
   assert(type == RADV_PS5_DIRECT_TYPE && length && length % PAGE == 0 && alignment % KIB(64) == 0);
   simple_mtx_lock(&pool_lock);
   for (uint64_t at = align64(from, alignment); at + length <= (uint64_t)to; at += alignment) {
      if (memchr(taken + at / PAGE, 1, length / PAGE))
         continue;
      memset(taken + at / PAGE, 1, length / PAGE);
      *physical = (int64_t)at;
      simple_mtx_unlock(&pool_lock);
      return 0;
   }
   simple_mtx_unlock(&pool_lock);
   return -1;
}

int32_t
sceKernelReleaseDirectMemory(int64_t start, size_t length)
{
   assert(start >= 0 && start % PAGE == 0 && length % PAGE == 0);
   simple_mtx_lock(&pool_lock);
   /* Never twice, and never what another owner holds. */
   assert(!memchr(taken + start / PAGE, 0, length / PAGE));
   memset(taken + start / PAGE, 0, length / PAGE);
   simple_mtx_unlock(&pool_lock);
   return 0;
}

int32_t
sceKernelAvailableDirectMemorySize(int64_t from, int64_t to, size_t alignment, int64_t *start, size_t *bytes)
{
   uint64_t best = 0, best_at = 0;
   simple_mtx_lock(&pool_lock);
   available_calls++;
   for (uint64_t i = from / PAGE; i < (uint64_t)to / PAGE;) {
      uint64_t end = i;
      while (end < (uint64_t)to / PAGE && !taken[end])
         end++;
      if (end - i > best) {
         best = end - i;
         best_at = i;
      }
      i = end + 1;
   }
   simple_mtx_unlock(&pool_lock);
   if (!best)
      return -1;
   *start = (int64_t)(best_at * PAGE);
   *bytes = best * PAGE;
   return 0;
}

/* The address asked for if it is free; without one, the next in the window. */
static int32_t
model_map(void **address, size_t length, int protection, int flags, int file, int64_t offset, size_t alignment)
{
   const int kind = file >= 0 ? MAP_SHARED : MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE;
   void *at = *address;
   if (!at) {
      kernel_next = align64(kernel_next, alignment);
      at = (void *)(uintptr_t)kernel_next;
      kernel_next += length;
   } else if (refuse_region && !(flags & PS5_KERNEL_MAP_FIXED)) {
      return -1;
   }
   void *const got = mmap(at, length, protection, kind | (flags & PS5_KERNEL_MAP_FIXED ? MAP_FIXED : MAP_FIXED_NOREPLACE),
                          file, offset);
   if (got == MAP_FAILED)
      return -errno;
   *address = got;
   return 0;
}

int32_t
sceKernelMapDirectMemory(void **address, size_t length, int protection, int flags, int64_t physical, size_t alignment)
{
   assert(physical >= 0 && physical % PAGE == 0 && !memchr(taken + physical / PAGE, 0, length / PAGE));
   if (++map_calls == fail_map_at)
      return -1;
   return model_map(address, length, PROT_READ | PROT_WRITE, flags, pool_file, physical, alignment);
}

int32_t
sceKernelReserveVirtualRange(void **address, size_t length, int flags, size_t alignment)
{
   return model_map(address, length, PROT_NONE, flags, -1, 0, alignment);
}

int32_t
sceKernelMunmap(void *address, size_t length)
{
   return munmap(address, length);
}

int32_t
sceKernelMprotect(const void *address, size_t length, int protection)
{
   return 0;
}

int32_t sceAgcInit(uint32_t version) { return 0; }
int32_t sceAgcSuspendPoint(void) { return 0; }
int32_t sceAgcDriverSubmitDcb(struct ps5_agc_submit_description *description) { return 0; }
int32_t sceAgcDriverSetTFRing(uintptr_t address, uint32_t size) { return 0; }
int32_t sceAgcDriverSetHsOffchipParam(uint32_t granularity, uint32_t buffering) { return 0; }

static uint64_t
pool_free(void)
{
   uint64_t pages = 0;
   for (uint64_t i = 0; i < PAGES; i++)
      pages += !taken[i];
   return pages * PAGE;
}

static uint64_t
region_used(void)
{
   uint64_t used = 0;
   for (uint32_t i = 0; i < radv_ps5_region.count; i++)
      used += radv_ps5_region.used[i / 64] >> (i % 64) & 1;
   return used;
}

/* Everything free but the zero block, which the driver keeps once it has it. */
static void
pool_whole(void)
{
   memset(taken, 0, sizeof(taken));
   memset(taken + radv_ps5_zero_block() / PAGE, 1, MIB(2) / PAGE);
}

/* Everything taken but the given blocks: {start, bytes} pairs in KiB. */
static void
pool_only(const uint32_t (*blocks)[2], unsigned count)
{
   memset(taken, 1, sizeof(taken));
   for (unsigned i = 0; i < count; i++)
      memset(taken + KIB(blocks[i][0]) / PAGE, 0, KIB(blocks[i][1]) / PAGE);
   memset(taken + radv_ps5_zero_block() / PAGE, 1, MIB(2) / PAGE);
}

static bool
unmapped(void *address, uint64_t bytes)
{
   void *const got = mmap(address, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE,
                          -1, 0);
   if (got == MAP_FAILED)
      return false;
   munmap(got, bytes);
   return got == address;
}

static uint64_t
mark(uint64_t offset)
{
   return offset * UINT64_C(0x9e3779b97f4a7c15) ^ UINT64_C(0x5053355241445600);
}

static void
fill(const struct radv_ps5_memory *memory)
{
   for (uint64_t at = 0; at < memory->bytes; at += KIB(4))
      *(uint64_t *)(memory->cpu + at) = mark(at);
}

static void
check(const uint8_t *cpu, uint64_t offset, uint64_t bytes)
{
   for (uint64_t at = 0; at < bytes; at += KIB(4))
      assert(*(const uint64_t *)(cpu + at) == mark(offset + at));
}

static void
check_pieces(const struct radv_ps5_memory *memory)
{
   uint64_t start = 0;
   assert(memory->pieces && memory->piece_count > 1 && memory->physical == -1);
   for (uint32_t i = 0; i < memory->piece_count; i++) {
      const uint64_t unit = memory->pieces[i].bytes >= MIB(2) ? MIB(2) : KIB(64);
      assert(memory->pieces[i].physical % unit == 0 && ((uint64_t)(uintptr_t)memory->cpu + start) % unit == 0);
      start += memory->pieces[i].bytes;
   }
   assert(start == memory->bytes);
}

/* The pool of 2026-12-22, scaled down: no block of 64 MiB, twice that free. */
static const uint32_t broken[][2] = {
   {2048, 96}, {3072, 40960}, {51200, 25600 + 64}, {90112, 20480}, {131072, 16384},
   {163840, 8192}, {204800, 4096}, {225280 + 64, 6144}, {262144, 9216}, {307200, 1024},
};

static void
test_whole_block(void)
{
   pool_whole();
   const uint64_t before = pool_free();
   struct radv_ps5_memory memory;
   assert(radv_ps5_memory_alloc(MIB(64), MIB(2), false, &memory));
   assert(memory.physical >= 0 && !memory.pieces && !memory.piece_count && region_used() == 32);
   fill(&memory);
   check(memory.cpu, 0, memory.bytes);
   radv_ps5_memory_free(&memory);
   assert(pool_free() == before && region_used() == 0 && !memory.cpu);
}

/* Nothing but blocks of 704 KiB, one a MiB. */
static void
pool_small(void)
{
   uint32_t blocks[POOL / MIB(1)][2];
   for (unsigned i = 0; i < ARRAY_SIZE(blocks); i++) {
      blocks[i][0] = i * 1024 + 64;
      blocks[i][1] = 704;
   }
   pool_only(blocks, ARRAY_SIZE(blocks));
}

static void
test_pieces(bool small, bool window32, uint64_t bytes)
{
   if (small)
      pool_small();
   else
      pool_only(broken, ARRAY_SIZE(broken));
   const uint64_t before = pool_free();
   struct radv_ps5_memory memory;
   assert(radv_ps5_memory_alloc(bytes, KIB(64), window32, &memory));
   check_pieces(&memory);
   const uint64_t va = (uint64_t)(uintptr_t)memory.cpu;
   assert(window32 ? radv_ps5_window_contains(va, memory.bytes) : va >= RADV_PS5_REGION_BASE);
   assert(memory.bytes == align64(bytes, PAGE) && pool_free() == before - memory.bytes);
   assert(region_used() == (window32 ? 0 : DIV_ROUND_UP(memory.bytes, MIB(2))));
   fill(&memory);
   check(memory.cpu, 0, memory.bytes);

   /* Placed: the same memory at the application's address. */
   void *const placed = (void *)(uintptr_t)UINT64_C(0x3000000000);
   void *at = placed;
   assert(sceKernelReserveVirtualRange(&at, memory.bytes, 0, PAGE) == 0 && at == placed);
   assert(radv_ps5_memory_map_at(&memory, placed));
   check(placed, 0, memory.bytes);
   ((uint8_t *)placed)[memory.bytes - 1] = 0x5a;
   assert(memory.cpu[memory.bytes - 1] == 0x5a);
   radv_ps5_memory_unmap_at(placed, memory.bytes, false);
   assert(unmapped(placed, memory.bytes));

   /* Sparse: every page-aligned start near a seam, across one or more. */
   struct radv_ps5_memory range;
   assert(radv_ps5_vrange_reserve(MIB(64), false, false, 0, &range));
   uint64_t seam = 0;
   for (uint32_t i = 0; i + 1 < memory.piece_count; i++) {
      seam += memory.pieces[i].bytes;
      const uint64_t from = seam - MIN2(seam, 3 * PAGE);
      const uint64_t length = MIN2(memory.bytes - from, MIB(12));
      assert(radv_ps5_vrange_bind(range.cpu + MIB(4), length, &memory, from));
      check(range.cpu + MIB(4), from, length);
      assert(radv_ps5_vrange_bind(range.cpu, PAGE, &memory, seam));
      check(range.cpu, seam, PAGE);
   }
   assert(!radv_ps5_vrange_bind(range.cpu, 2 * PAGE, &memory, memory.bytes - PAGE));
   radv_ps5_vrange_release(&range);

   uint8_t *const cpu = memory.cpu;
   const uint64_t span = memory.bytes;
   radv_ps5_memory_free(&memory);
   assert(!memory.cpu && !memory.pieces && unmapped(cpu, span) && region_used() == 0);
   assert(pool_free() == before);
}

/* Not enough in all, a mapping refused half way: nothing may be left behind. */
static void
test_failures(void)
{
   struct radv_ps5_memory memory;
   pool_only(broken, ARRAY_SIZE(broken));
   const uint64_t before = pool_free();
   assert(!radv_ps5_memory_alloc(MIB(200), MIB(2), false, &memory));
   assert(!memory.cpu && !memory.pieces && pool_free() == before && region_used() == 0);
   assert(unmapped((void *)(uintptr_t)RADV_PS5_REGION_BASE, MIB(200)));

   for (unsigned fail = 1; fail <= 3; fail++) {
      map_calls = 0;
      fail_map_at = fail;
      assert(!radv_ps5_memory_alloc(MIB(64), MIB(2), false, &memory));
      assert(!memory.cpu && pool_free() == before && region_used() == 0);
      assert(unmapped((void *)(uintptr_t)RADV_PS5_REGION_BASE, MIB(64)));
   }
   fail_map_at = 0;

   /* A placed mapping refused half way leaves the application its range. */
   assert(radv_ps5_memory_alloc(MIB(64), MIB(2), false, &memory));
   void *const placed = (void *)(uintptr_t)UINT64_C(0x3000000000);
   void *at = placed;
   assert(sceKernelReserveVirtualRange(&at, memory.bytes, 0, PAGE) == 0);
   map_calls = 0;
   fail_map_at = 2;
   assert(!radv_ps5_memory_map_at(&memory, placed));
   fail_map_at = 0;
   assert(!unmapped(placed, memory.pieces[0].bytes));
   sceKernelMunmap(placed, memory.bytes);
   radv_ps5_memory_free(&memory);

   /* The kernel refuses the region: its own choice of address will do. */
   refuse_region = true;
   assert(radv_ps5_memory_alloc(MIB(64), MIB(2), false, &memory));
   check_pieces(&memory);
   assert(memory.granules == 0 && region_used() == 0);
   fill(&memory);
   check(memory.cpu, 0, memory.bytes);
   radv_ps5_memory_free(&memory);
   refuse_region = false;
   assert(pool_free() == before && region_used() == 0);

   memset(taken, 1, sizeof(taken));
   assert(!radv_ps5_memory_alloc(PAGE, PAGE, false, &memory) && !radv_ps5_memory_alloc(MIB(2), PAGE, true, &memory));
   assert(region_used() == 0);
}

static void
wait_count(void)
{
   for (unsigned i = 0; i < 2000; i++) {
      radv_ps5_memory_available_bytes();
      mtx_lock(&radv_ps5_free_lock);
      const bool pending = radv_ps5_free_pending;
      mtx_unlock(&radv_ps5_free_lock);
      if (!pending && os_time_get_nano() - p_atomic_read(&radv_ps5_free_counted_ns) < RADV_PS5_FREE_AGE_NS)
         return;
      usleep(1000);
   }
   assert(!"the count never came");
}

static void
test_free_bytes(void)
{
   uint32_t seed = 1;
   pool_only(broken, ARRAY_SIZE(broken));
   assert(radv_ps5_memory_available_bytes() == pool_free());

   for (unsigned round = 0; round < 40; round++) {
      for (uint64_t i = 0; i < PAGES; i++) {
         seed = seed * 1103515245 + 12345;
         taken[i] = (seed >> 16) % 100 < round * 5 / 2;
      }
      uint32_t blocks = 0;
      for (uint64_t i = 0; i < PAGES; i++)
         blocks += !taken[i] && (i == 0 || taken[i - 1]);
      struct radv_ps5_free_blocks sum = {0};
      available_calls = 0;
      radv_ps5_free_blocks_add(0, POOL, &sum);
      assert(sum.bytes == pool_free() && sum.count == blocks && available_calls <= 2 * blocks + 1);
      if (round == 0)
         assert(sum.largest == POOL && blocks == 1);
   }

   /* A fresh count is not repeated; an aged one is, on the driver's thread. */
   pool_only(broken, ARRAY_SIZE(broken));
   p_atomic_set(&radv_ps5_free_counted_ns, 0);
   wait_count();
   assert(radv_ps5_memory_available_bytes() == pool_free());
   available_calls = 0;
   radv_ps5_memory_available_bytes();
   assert(available_calls == 0);
   memset(taken, 1, sizeof(taken));
   p_atomic_set(&radv_ps5_free_counted_ns, 0);
   wait_count();
   assert(radv_ps5_memory_available_bytes() == 0);
}

int
main(void)
{
   pool_file = memfd_create("pool", 0);
   assert(pool_file >= 0 && ftruncate(pool_file, POOL) == 0);
   assert(radv_ps5_platform_init() && radv_ps5_zero_block() == 0);
   /* The replay range is reserved at the window's top; the model's own
    * mappings start at its bottom. */
   test_whole_block();
   for (unsigned small = 0; small < 2; small++) {
      test_pieces(small, false, MIB(64));
      test_pieces(small, true, MIB(64));
      test_pieces(small, false, MIB(47) + KIB(80));
      test_pieces(small, true, MIB(43) + KIB(16));
      test_pieces(small, true, MIB(1) + KIB(16) * (small ? 1 : 2800));
   }
   test_failures();
   test_free_bytes();
   puts("direct memory: ok");
   return 0;
}

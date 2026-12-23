# WoW freezes and the voice chat crash

What we learned in December 2026 about four separate bugs, so the work can
resume if one of them comes back:

| Bug | What the player sees | Cause | Status on 2026-12-23 |
| --- | --- | --- | --- |
| [Gameplay freeze](#gameplay-freeze) | The picture stops during play or a loading screen and never recovers | Deadlock on the title heap | Cause known, fixed |
| [Freeze in crowds](#freeze-in-crowds) | The picture stops in a place full of players and never recovers | The memory shared by CPU and GPU runs out | Cause known, memory use reduced, no freeze since |
| [Exit freeze](#exit-freeze) | **Exit Game** never finishes | Stale upper bits in a one-byte syscall argument | Cause known, fixed |
| [Voice chat crash](#voice-chat-crash) | The whole app closes with the PS5 error screen | Unknown. It followed a failed transcription | Recovery and logging added, not yet exercised |

The fixes are in `main` and in releases after 01.000.025. Release 01.000.025
and earlier have all three freeze bugs. See [Where the fixes are](#where-the-fixes-are).

Testing stopped by choice, not because it was finished. For the
gameplay freeze, the exit freeze and the voice crash, the last test build had
all the fixes and ran one session of about 99 minutes with no freeze, no
warning lines and a normal exit. The original target was five such sessions.
The bugs were intermittent, so one clean session is encouraging but not proof.
The freeze in crowds has [its own test results](#test-results-in-crowds).

## If it happens again

1. **Leave the game frozen.** Restarting destroys the evidence.
2. Load klogsrv on the console and record from a computer for at least 45
   seconds, using the console's address:

   ```sh
   nc CONSOLE_IP 3232 > wow-hang-$(date +%Y%m%d-%H%M%S).klog
   ```

   Recording a whole session is better, about 6 MB an hour. It is safe to
   leave klogsrv running while playing. The first report is often lost if
   recording starts after the freeze.
3. Note the build, the time played, and whether it froze in play or on exit.
4. Search the log:

   ```sh
   grep -nE 'title (hang|dirquery)|private heap map|native thread fault|voice event=(decode_error|final)' FILE
   ```

| What the log shows | Meaning |
| --- | --- |
| `title hang server ... step=timer_callback` with the same `seq` in every sample, and `title hang suspend ... interrupted_unix=1` | The gameplay freeze. Resolve `interrupted_rip` as described below |
| `title dirquery spin` or `title dirquery break` | The exit freeze's loop. With the argument fix in the build this should never appear, so the fix is missing or incomplete |
| Main thread in an infinite wait on a `type=Thread` object, server responsive | WoW is waiting for another thread to end. Find that thread |
| `title hang watchdog` once during an exit that then finishes | Probably harmless, see [A slow exit](#a-slow-exit-is-not-a-freeze) |
| `voice event=decode_error` | A failed transcription, with its error code |
| `wine: title native thread fault` | A crash on a thread Wine did not create, such as voice. The address is the real one |
| `radv/ps5 memory: free_mib=` close to 0 in the last lines before the freeze | The [freeze in crowds](#freeze-in-crowds) |
| None of these | Probably a new bug. Do not assume it is one of the four |

The watchdog reports once no frame has been presented for 15 seconds.
The `title hang server`, `callback`, `suspend` and `last` lines are **not in
normal builds**. They need the [extra diagnostics](#extra-diagnostics). The other
`title hang` lines are always there.

klog drops lines under load, and an incomplete log misled us more than once.
A missing line is weak evidence.

## Gameplay freeze

### Cause

On the PS5 the Wine server runs inside the game's process. Upstream Wine runs
it as a separate process, so this deadlock cannot happen there.

1. Wine suspends a WoW thread with `SIGUSR1`. The signal can land while that
   thread is inside `mspace_malloc` or `mspace_free`, holding the lock of a
   title heap arena.
2. The thread waits in the signal handler for the server to resume it.
3. The server frees a block that belongs to the same arena. Direct requests
   run on WoW's own threads, so server objects end up in those arenas, and the
   heap sends each free back to the arena that owns the block.
4. The server waits for the lock, and the lock's owner waits for the server.

Both captured cases match. In the traced freeze the server was stuck in
`thread_timeout` → `end_wait` → `free`:

```text
title hang server sample=3/3 seq=51797730 route=loop step=timer_callback target=35260
title hang suspend tid=0024 sample=3/3 phase=wake interrupted_unix=1 interrupted_rip=0000000000bb8835
```

`target` is the callback's offset in `wineserver.so`, in hex. `0x35260` was
`thread_timeout` in that build. `interrupted_rip` is in `game.bin`, loaded at
`0x400000`. It resolved to `mspace_free` here and to `mspace_malloc`
(`0xbb6eba`) in a freeze on a loading screen. Offsets change with every build:
use that build's own unstripped files and `llvm-symbolizer`.

Freezes came after 20 to 65 minutes, because the signal has to land in a very
short window. The DualSense work was suspected at first and is unrelated.

### Fix

Wine `5717dce`, in `server/main.c`. The in-process server gets its own heap and
no longer shares a lock with WoW's threads. Its first memory comes from the
title heap, before requests start. After that it uses `mmap` first and falls
back to the title heap. Freed memory is reused and, apart from blocks over
64 MiB, not returned.

Each new chunk logs `wineserver: private heap map`. The 99-minute session
stayed at three chunks, 24 MiB. A total that keeps climbing would mean a leak.

If this freeze returns with the fix in place, check first whether the server is
again waiting on a lock that a suspended thread could hold. The heap was
the lock we caught, but any lock shared by the server and WoW's threads can
fail the same way. The alternative we did not build is to delay the suspend
until the thread has left the heap.

## Freeze in crowds

Seen twice on 2026-12-22, in Thunder Bluff and in Orgrimmar, after about 65
and 16 minutes.

### Cause of the freeze in crowds

CPU, GPU and the helper processes share one pool of 11.44 GB. When it is full,
WoW cannot create its next 64 MB graphics heap (`0x8007000E`) and hangs
on its own lock. In the frozen game we read, 77 MB was left. Two things
filled the pool:

- **Player textures.** WoW builds about 18 MB of uncompressed textures in
  ordinary memory for each player coming into view. That was about 1.3 GB
  in the last 6 to 30 seconds.
- **The speech model.** It held 1.4 GB from the first voice message until the
  game closed, and never used 494 MB of that.

Fragmentation looked like the cause at first and was not: memory of the helper
processes had been counted as free.

### What changed

| Commit | Change |
| --- | --- |
| `8db5b49` | The driver builds large buffers from smaller blocks, counts video memory once and keeps 2 GB for the CPU side |
| `cfe2343` | The speech model takes 494 MB less. It unloads after 5 minutes idle, after 30 seconds with less than 2 GB free, and at once below 1 GB |
| `1233b3b` | The default WoW settings use smaller player textures (`componentTextureLevel 1`) |

The launcher installs the default settings only where WoW has none. **Reset all
settings** in its menu applies them to an existing installation. It never
does that by itself, because players may want higher settings.

### Test results in crowds

No freeze and no memory errors in about three and a half hours:

| Session | Play | Lowest free memory |
| --- | --- | --- |
| 2026-12-22, 25 minutes | Mostly crowded Orgrimmar | 2.0 GB |
| 2026-12-23, about 2 hours | 90 minutes standing still in crowded Orgrimmar, then normal play | 2.0 GB |
| 2026-12-23, about 1 hour | Normal play, moving between places | 2.0 GB |

Free memory was usually near 3 GB. The lows came while the speech model was
loaded. The frozen game had 77 MB left. WoW also closed normally after
the 2-hour session.

This is good evidence but not proof. The changes make room, they do not remove the
limit, so a larger crowd or higher settings could still fill the pool.

The driver logs `radv/ps5 memory: free_mib= driver_mib=` every 30 seconds. If
the freeze returns, also copy WoW's `_forever_/Logs/gx.log` before starting
the game again, because WoW overwrites it. The next place to save memory is the
four helper processes, up to about 400 MB, which needs an SDK rebuild.

## Exit freeze

### Cause

WoW's main thread waits, without a time limit, for its other threads to end
(`Wow.exe+0x2d990b`). One of them, a WMI thread listing drives, never does:

`wbemprox fill_diskdrive` → `GetLogicalDrives` → `NtQueryDirectoryObject`

It asks for entry 0 of `\??` about 890 times a second, and always gets entry 0:

```text
title dirquery spin tid=01c4 index=0 calls=10000 restart=0 ctx_now=1 last_status=0 last_written=1 last_readback=1
```

The position is saved correctly (`ctx_now=1`) and `restart` prints as 0, yet the
list restarts on every call. The disassembly explains it:

- The Windows-side caller writes only the low byte of the `BOOLEAN restart`
  stack slot, as the Windows ABI allows. The other bytes keep old stack contents.
- The syscall dispatcher passes on the whole 64-bit slot.
- Clang's Unix-side code expects small arguments to be extended to 32 bits. It
  tests all 32 (`testl %r8d,%r8d`), so leftover bytes turn FALSE into TRUE.
- The log and the server read only the low byte, so both showed 0.

It depends on what was left on the stack, so it is intermittent. It also
happens during play: one session had three loops in about 30 seconds, broken by
the safety net below. Freezes came after about an hour, but another hour-long
session exited normally, so play time alone does not trigger it.

### Fix

Wine `da755d0`. Any syscall argument narrower than 32 bits has this problem, so
the fix covers all 46 affected syscalls: 39 in `ntdll` and 7 in `win32u`. Small
wrappers take the full slot and truncate it to the real type. They are in
`dlls/ntdll/unix/ps5_syscall_args.h` and `dlls/win32u/ps5_syscall_args.h`.

**A new syscall with an argument under 32 bits needs a wrapper too.** Build the
list from the compiler's debug info. Searching the source for `BOOLEAN` found
only 36.

Wine `27f30d5` is a safety net. After 15,000 identical queries, about five
seconds, it ends the listing and logs `title dirquery break`. It hides the
symptom without fixing the cause. The clean 99-minute session never needed it.

### A slow exit is not a freeze

A normal exit takes about 10 to 20 seconds. WoW saves files and closes its
connections after the last frame, then the launcher gives leftover processes 2
seconds. In the 99-minute session the watchdog reported a 15.7-second stall, but
the main thread was already in `NtTerminateProcess` and the app closed with
status 0.

`Exit spawn failed : 0x80aa001a ELF path=exit` appears on every normal exit.
Blocking WoW's telemetry host was tried and made the exit slower.

## Voice chat crash

### What happened

It happened once, on 2026-12-22, and is separate from the freezes. The first
recording after the speech model loaded failed. The next recording crashed the app:

```text
voice event=model_loaded session=13 status=0 elapsed_ms=6310
voice event=final session=13 samples=33536 status=-1 elapsed_ms=614
voice event=start session=15
# signal: 11 (SIGSEGV)
# fault address: 00000000000002f0
```

The crash was in native code on the voice decoder thread: `decode` →
`voice_transcribe` → `whisper_full` → `whisper_encode_internal` →
`whisper_build_graph_conv` → `ggml_new_graph`.

**Address `0x2f0` is misleading.** Wine's crash handler reads per-thread data
that this thread does not have, so the handler crashed as well and hid the
original address.

### What we do not know

- Why the first transcription failed. The build did not log a reason. A
  GPU allocation or submission failure is only a guess.
- Whether reusing the speech model after that failure caused the crash. It is
  the main suspect, because the crash came on the next use.

The 6.3-second model load is not a clue. A later session loaded in the same time
and worked. It is also why the first recording after starting the game is slow.

### Changes

- `ps5/title/voice.cpp`, in `main`: after a failed transcription the model is
  discarded, reloaded and tried again, once per recording. The failure is
  logged as `voice event=decode_error` with `kind` (`whisper`, `system`,
  `memory` or `other`), `code` and `retry`.
- Wine `5b57b08`: a crash on a thread without Wine data logs
  `wine: title native thread fault` with the real address. The fault then
  repeats, so the PS5 crash report shows it too.

In the 99-minute session, 36 of 37 recordings were transcribed and the other was
replaced by the next recording. Nothing failed, so the reload and retry have not
run on a console.

If it returns, start with `kind` and `code` from the first `decode_error`, then
the native fault address. Save the klog promptly: the console deleted the core
dump after its crash report.

## Where the fixes are

The Wine commits are on `main` of the Wine repository, on top of `33d0fe7`.
`ps5/release/deps.json` and `ps5/wine-ps5.lock` pin the last one. The
test builds used the same patches under other commit IDs, which appear in the
saved logs and build folders.

| Wine commit | ID in the test builds | Purpose |
| --- | --- | --- |
| `5717dce` | `3c33e53` | Gameplay freeze fix |
| `27f30d5` | `c3648cf` | Loop safety net and reports |
| `da755d0` | `a614062` | Exit freeze fix |
| `5b57b08` | `b9d8599` | Real address for native thread crashes |

`main` differs from the last test build only by leaving out the extra
diagnostics below. That exact combination has not had a long play session.

### Extra diagnostics

Test commit `339eed1` records what the server is running and which
instruction a suspend interrupted. That is how the gameplay freeze was solved. It
is unpublished: the patch is in the `wine-freeze-fixes` folder with the
maintainer's local builds. If a freeze returns and the normal log does not explain
it, apply that patch to the pinned Wine, update the pin on a test branch and
rebuild.

### Test builds and logs

The last test build is `voice-channels-09e637fd93`. Its branches were deleted after
the merge, and bundles of them are in `wine-freeze-fixes`. The captured logs are
with the local builds:

| Capture | Local folder or file |
| --- | --- |
| Gameplay freeze | `voice-touch-loop-d1d45bd57b/timer-freeze/` |
| Exit freezes | `exit-freeze-2026-12-20-1745/` and `server-heap-980f61f110/exit-freeze/` |
| Loops during play, 2026-12-21 | `klog/klog-20261221-213259.log`, lines 8540 to 8597 |
| Voice crash | `syscall-args-95f6955ac0/voice-crash/` |
| Clean 99-minute session | `klog/klog-20261222-111810.log`, from line 14971 |

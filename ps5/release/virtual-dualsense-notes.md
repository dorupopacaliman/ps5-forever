# DualSense in WoW and intermittent freeze investigation

**DualSense is the default when no controller preference is saved.**
XInput remains available as a fallback. The DualSense Edge passed the
input and rumble checks below. Four captured freezes share a main-thread
wait in Wine. The cause remains unknown. If one recurs, start with
[Capturing another freeze](#capturing-another-freeze).

## Using the controller

In the Forever menu over Battle.net, choose **Controller in WoW** and
**Touchpad mouse in WoW** before launching the game. Restart WoW after
changing either. Battle.net retains its pointer in all four combinations.

| Controller | Touchpad mouse on (default) | Touchpad mouse off |
| --- | --- | --- |
| XInput | Mouse gestures and click | Touchpad corners send numpad 7, 9, 1, 3 |
| DualSense | Mouse gestures and click, HID contacts suppressed | WoW receives the touchpad button and up to two contacts |

The settings live in `C:\wineps5-mouse.txt` as `dualsense` and
`touchpad_mouse`. Both default to on. A missing file or an older file with
no `dualsense` key uses DualSense. A saved `dualsense=off` keeps XInput and
`dualsense=on` keeps DualSense. Startup reads these settings without
rewriting the file. Changing the controller leaves touchpad and scroll
preferences intact.

If detection fails, record the existing settings before
trying `/console GamePadBackend 1` and restarting WoW. Backend 1 (SDL)
was used for the successful enumeration test. Preserve the player's Config.wtf.

Check `/dump C_GamePad.GetAllDeviceIDs()` and which device responds to input.
The test client showed **DualSense Wireless Controller** as ID 1 and an
empty ID 2. A nonresponsive entry also existed before this change. IDs can
change. Look for one responding controller and no duplicate XInput device.

## What was verified

The build IDs below are the first ten digits of the package SHA-256.
They identify local test packages, not Git commits.

| Build | Observation on PS5 |
| --- | --- |
| `145b03b2a7` | Live pad input, native touchpad action with the mouse off, L3 + R3 keyboard and voice worked. Neither Low nor the voice pulse vibrated. |
| `b7e734766d` | Compatible rumble restored the voice pulse. Low alone was silent. A later voice pulse replayed a stronger effect even after Low was set to zero. |
| `dda2a461e8` | Low produced a short vibration. After setting Low to zero, holding L3 + R3 produced only the short voice pulse. Both controller modes completed separate 20-minute sessions. Further DualSense play had no reported recurrence. |
| `8b17bf75ec` | With DualSense enabled, WoW froze about 20 minutes into play. The character had been idle for about one minute. This was the build before the voice and touchpad update. |

ConsolePort was unavailable during testing. Verify its bindings, two-finger
tracking, motion, RGB, adaptive triggers, reconnects and backend 0 separately.
The Low pulse may have ended naturally before the zero command. An explicit
mid-effect stop and the High channel still need hardware verification.
Keep XInput available while testing.

## Capturing another freeze

1. Distinguish a brief stall that recovers from a persistent hang. Short
   entry stutters also occurred in XInput and predate the DualSense work.
2. For a persistent hang, leave the game open. Ask the player to enable
   **klogsrv** immediately. FTP is unnecessary. Record the controller mode,
   backend, build, zone, last action, time since launch and which services
   were already running. A late capture can miss early watchdog samples.
3. On the host, save about 45 seconds from the console's klog stream.
   With `PS5_HOST` set to the console address, run the following command
   and interrupt it with Ctrl+C after the samples arrive.

   ```sh
   nc "${PS5_HOST:?Set PS5_HOST first}" 3232 > "wow-hang-$(date +%Y%m%d-%H%M%S).klog"
   ```

4. Look for `title hang diagnostic`, `title hang wait`, `title hang thread`
   and `title hang stack` from the same event across multiple samples. Check
   whether pad polling and audio summaries continue. Save the raw log
   privately before closing the game and stopping klogsrv.
5. Compare world entry and the same activity in XInput on the same build.
   Keep the other settings and background services consistent. If needed,
   arrange a capture from launch on the next run. Do not assume the last
   action caused the hang.

### Evidence from the four freezes

- On `145b03b2a7`, WoW froze after Low, while High was being typed. High
  was never submitted. The main thread's saved Windows context was
  `winevulkan.dll+0x15110` in vkGetDeviceImageMemoryRequirements.
- On `dda2a461e8`, WoW froze at world entry before manual vibration testing.
  FTP was enabled. The saved context was `ntdll.dll+0x55fa4` at the
  NtCreateEvent stub return. Both captures started after the freeze.
- In those two captures, only thread 0024 showed `suspend_wait=1` in samples
  3–5. Sample 3 reported `server_lock=busy` and `virtual_mutex_owner=0000`.
  Pad polling continued and audio underruns increased. The saved instruction
  identifies where execution was interrupted. The lock owner was unknown.
- On `8b17bf75ec`, the idle freeze had the same `suspend_wait=1` and
  `signal=1` on thread 0024 across samples 3–5. The saved Windows address
  was `win32u.dll+0xcf5c`, the return in the NtGdiCreateDIBSection stub.
  The first stack entry was `gdi32.dll+0x256d0` in CreateDIBSection.
  The native instruction and stack pointers matched the world-entry
  freeze. Pad polling continued. Audio underruns rose from 3,546 to
  29,803, one per output grain over the captured interval. The capture
  began partway through sample 3, retaining 48 thread records. The
  server-lock result was missing. Samples 4 and 5 signaled all 81 threads
  but skip both the server dump and the virtual-memory lock check on this
  build. Their `virtual_mutex_owner=0000` is an unmeasured default.

- On private build `ef924d5633`, WoW froze on the loading screen. Samples
  3–5 of event 1 span about 28 seconds. All three show `server_lock=busy`
  and the same `seq=39347208 route=loop client=0000 req=- step=dispatch`.
  Thread 0024 stayed in `phase=wake last_apc=-1 interrupted_unix=1` with
  interrupted RIP `0xbb6eba`. Its saved Windows context was again the
  NtCreateEvent stub return. Pad polling continued as audio underruns rose.
  The snapshot shows no server progress across the samples. No direct or
  queued request handler, signal send or wake write was marked active.

The player recalls similar freezes before virtual DualSense. There is no
matching capture from that period. Prioritize the shared Wine wait path.
The three different saved Windows addresses do not identify a common
game action, and the captures cannot establish controller involvement.

### Where to resume in Wine

Use the [tested Wine source](https://github.com/dorupopacaliman/ps5-forever-wine/tree/33d0fe79c733506d00af2144a0119a3c8d92f364).
The in-process server shares `inprocess_request_mutex` between direct
requests and queued child requests. Check these paths first.

- `server/async.c` and `server/thread.c` can deliver I/O completion through
  APC_ASYNC_IO and SIGUSR1. In `dlls/ntdll/unix/signal_x86_64.c`, the
  watchdog flag spans `wait_suspend`. That function calls interruptible
  `server_select` with a zero timeout. The flag alone cannot distinguish
  a suspension request from system APC delivery.
- In `server/request.c`, direct selects compete with the server loop.
  Normal Wine server calls mask SIGUSR1. The PS5 path in
  `virtual_locked_server_call` releases the virtual-memory mutex before
  calling the server. No recursive lock acquisition was established.
- `send_thread_wakeup` writes to the wait channel while holding the server
  lock. Check whether a write stalls before changing it. Dropping a wake
  could strand a waiter.

Private test build `ef924d5633` combines the voice and touchpad changes
from `95b75b1dab` with `watch-late.patch` against Wine `33d0fe7`. The patch
includes the earlier `watch.patch`. The host contention test, full host
suite and both runtime qualification checks passed. All ten changed files
were backed up, installed and verified by reading them back from the PS5.
The loading-screen capture above verified logging on hardware. Keep raw
logs and instrumentation out of releases.

- Check `title hang wait` for lock availability in samples 4 and 5, taken
  10 and 30 seconds after the first sample. When busy, `title hang server`
  reports the request sequence, route, client, handler time, stage and
  target without waiting for the lock. Compare the same event across
  samples. A fixed sequence with increasing handler time suggests a stuck
  request. A changing sequence shows progress. Only on the direct path
  does the requesting thread execute the handler itself.
- Compare `title hang suspend` for thread 0024 with those server samples.
  It distinguishes a select request, system APC processing and waiting
  for a wake. `last_apc=-1` means no APC has been dispatched yet in that
  signal wait. The interrupted native address is separate from the
  current native address in `title hang thread`.

The loading-screen capture narrows the next check to the server loop.
In `server/thread.c`, the normal zero-timeout `SELECT_NONE` path through
`check_wait` returns immediately unless the thread or process is suspended.
The main thread reached `wait_select_reply`. Check who suspended it and
whether a resume reached the server. No suspend counts were captured yet.
The loop marker also covers work between handlers, including timers and
descriptor callbacks. A zero handler time on this route is unmeasured.

Private build `d1d45bd57b` combines the same touchpad and voice sources
with `watch-loop.patch`, which includes the earlier diagnostics and applies
directly to `33d0fe7`. The host suite and both runtime checks passed.
All seven files changed from `ef924d5633` were backed up, installed and
verified on the console. In-game verification is pending. Compare
`title hang last` records with the waiting TID. They hold the latest
events globally, so a different target can overwrite an earlier event.
For `title hang callback`, look up the signed `offset_from_watch_request`
in the matching build's private `callback-offsets.tsv` or add it to the
address of `watch_request` in the matching unstripped wineserver.
Subtract one from `fd_plus_one` for a descriptor callback.

## Implementation and rumble troubleshooting

The GPU parent owns the physical pad. [runtime-input.c](../probes/psmkit-wine/runtime-input.c)
filters keyboard and voice chords before packing a 64-byte USB input report.
The winebus child polls every 8 ms plus IPC time via `wineDualSenseExchange`
in [native-entry.c](../probes/psmkit-wine/native-entry.c). Disconnects yield
neutral input. The same channel carries 48-byte USB output reports. Pairing,
firmware and calibration replies are synthetic. Player indicator LEDs have
no known setter in the current SDK. Audio-driven haptics are outside this path.

Only DualSense mode starts the restricted PlugPlay and winebus services
and hides XInput. Keep the HID interface free of the XInput `IG_` marker.
The PS5 ntdll ioctl fix applies in both modes. After a successful buffer
barrier, unhandled device requests must still reach the server. Returning
success early previously left HidD_GetAttributes with an empty result.
Keep the public fork URL and revision consistent in [deps.json](deps.json)
and [wine-ps5.lock](../wine-ps5.lock).

1. Hold L3 + R3 with Voice-to-Text enabled. The 65 ms pulse bypasses Wine.
   If silent, check the active Edge profile, PS5 vibration intensity and
   the startup log `title pad compatible rumble rc=`. Both modes use
   `scePadSetVibrationMode(handle, 2)` for two-motor output, following
   [Playmuth's fix](https://prosperostore.net/app/FAKE78002/).
2. Check `/dump GetCVar("GamePadVibrationStrength")`. It was 1 in testing.
   Run `/run C_GamePad.SetVibration("Low", 1)`, then
   `/run C_GamePad.SetVibration("Low", 0)`. Hold L3 + R3 again and check
   that only the short pulse plays. Repeat with High if needed.
3. If only voice works, inspect the bounded `title pad rumble` motor and
   return-code logs from launch. [SDL2's PS5 driver](https://github.com/libsdl-org/SDL/blob/SDL2/src/joystick/hidapi/SDL_hidapi_ps5.c#L634-L657)
   can clear both emulation bits to stop. The input thread applies the
   latest motor state, including a stop received during a voice pulse.

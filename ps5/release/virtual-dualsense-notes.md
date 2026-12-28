# DualSense in WoW

WoW sees the PS5 controller as a DualSense. There is no other mode: up to
01.000.025 it was an XInput controller, and 2.0 removed that. The DualSense Edge
passed the input and rumble checks below. WoW sees it as a standard DualSense,
without its extra buttons.

## Using the controller

In the Forever menu over Battle.net, choose **Touchpad mouse in WoW** before
launching the game. Restart WoW after changing it. Battle.net keeps its pointer
either way.

| Touchpad mouse | Touchpad in WoW |
| --- | --- |
| On (default) | Mouse gestures and click, HID contacts suppressed; a two-finger press is WoW's touchpad button |
| Off | WoW receives the touchpad button and up to two contacts |

WoW's Gamepad UI binds the touchpad button (PADBACK) to Focus UI by default.
The PS5 keeps **Create** for its capture menu and the **PS** button for itself,
so WoW sees neither.

The setting is `touchpad_mouse` in `C:\wineps5-mouse.txt`, on by default. A
`dualsense` key from a test build is ignored.

If detection fails, record the existing settings before
trying `/console GamePadBackend 1` and restarting WoW. Backend 1 (SDL)
was used for the successful enumeration test. Preserve the player's Config.wtf.

Check `/dump C_GamePad.GetAllDeviceIDs()` and which device responds to input.
The test client showed **DualSense Wireless Controller** as ID 1 and an
empty ID 2. A nonresponsive entry also existed before this change. IDs can
change. Look for one responding controller and no duplicate XInput device.

## ConsolePort

Tested on the console on 2026-12-27. It works with WoW's Gamepad UI **off**.
With it on, WoW repeats "ConsolePort has been blocked from an action only
available to the Blizzard UI" without end and can appear frozen. The log had
1,899 blocked `SetPreferredGamepadInteractTarget()` calls in 73 seconds.
Closing the popup triggers the next one. The loop is in WoW's interface code,
not in the launcher or Wine.

- Focus UI belongs to the Gamepad UI, so it is not available with ConsolePort.
- ConsolePort 3.3.22's PlayStation preset puts the game menu on the PS button
  and the bags on Create. Neither reaches WoW, so bind them to other buttons.
- ConsolePort has its own stick mouse and interface cursor. The launcher's
  touchpad mouse is separate.

WoW's Gamepad UI is the better fit for this project. Not every ConsolePort
feature was tested.

## ImprovedForever Vibration

By its code, version 0.7.1 needs nothing the launcher lacks. It uses only WoW's Low and High
vibration and the stop call, and all three reach the motors. A voice pulse
overrides it for 65 ms, then its latest vibration returns.

`/if vibe` tests each motor. Steps 3 and 4 (LTrigger and RTrigger) stay silent,
because SDL2 has no trigger rumble for the DualSense.

Tested on the console: Low, High and both together are felt. Up to 2.0.2, plain
`/if vibe` lost its first step (Low), most likely because the PS5 keyboard was
still closing. The launcher now repeats motor commands at that point, and the
first step is felt.

## What was verified

The build IDs below are the first ten digits of the package SHA-256.
They identify local test packages, not Git commits.

| Build | Observation on PS5 |
| --- | --- |
| `145b03b2a7` | Live pad input, native touchpad action with the mouse off, L3 + R3 keyboard and voice worked. Neither Low nor the voice pulse vibrated. |
| `b7e734766d` | Compatible rumble restored the voice pulse. Low alone was silent. A later voice pulse replayed a stronger effect even after Low was set to zero. |
| `dda2a461e8` | Low produced a short vibration. After setting Low to zero, holding L3 + R3 produced only the short voice pulse. Both controller modes of that time (DualSense and XInput) completed separate 20-minute sessions. Further DualSense play had no reported recurrence. |

In 37 saved console logs, every start turned on compatible rumble and motion
without an error. All 134 logged motor commands returned 0, but they are the
voice pulse (70/70, then 0/0): only the first 12 of each launch are logged.

On 2026-12-27 the whole path was reviewed against SDL2's PS5 driver, the SDL
version inside WoW's client. The input and output report layouts, calibration
and feature report sizes match it, and the controller tests pass on the Mac. The
battery byte stays 0, which is harmless: SDL2 reports a USB controller as wired.

On 2026-12-28 the user confirmed on the console, with commit `f8144b4`:

- Plain `/if vibe` right after the PS5 keyboard: Low is felt.
- PS5 menu opened during a vibration, then closed: nothing keeps buzzing, also
  after a voice recording.
- Controller turned off while running and on again: the character stops, then
  movement and vibration work again.

The console log was not recorded during this test.

### Not tested on the console

- Adaptive triggers and light bar colors. Look for `title pad triggers` and
  `title pad light` in the log for the PS5's answers. WoW's add-on interface has
  no call for adaptive triggers.
- Gyro direction in WoW, and two-finger tracking.
- Stopping a rumble mid-effect. The Low pulse may have ended by itself before
  the zero command.
- A broken connection between winebus and the launcher, described below.
- `GamePadBackend 0` (Default) on its own. 1 is SDL and 2 is Paddle.

### When something fails

- An unreadable controller holds nothing down after about 0.1 seconds. A
  controller that never opened, or whose handle is no longer valid, is opened
  again every second.
- If the connection between winebus and the launcher breaks, WoW gets a
  controller with nothing pressed, and the motors stop after 2 seconds. The
  connection itself does not come back: restart the launcher.
- After a reconnect, compatible rumble, motion, the light bar color and the
  trigger effects are set again. A rumble that was playing is not.
- Motor commands are sent again for 2 seconds after the PS5 keyboard or menu
  gives the controller back, and after the PS5 refuses one.
- The motion clock never steps back. SDL2 would read that as a counter wrap and
  jump about 24 minutes ahead.

## Implementation and rumble troubleshooting

The GPU parent owns the physical pad. [runtime-input.c](../probes/psmkit-wine/runtime-input.c)
filters keyboard and voice chords before packing a 64-byte USB input report.
The winebus child polls every 8 ms plus IPC time via `wineDualSenseExchange`
in [native-entry.c](../probes/psmkit-wine/native-entry.c). A disconnect that
the PS5 reports yields neutral input. The same channel carries 48-byte USB output reports. Pairing,
firmware and calibration replies are synthetic. Player indicator LEDs have
no known setter in the current SDK, and the microphone light is ignored. Audio-driven haptics are outside this path.

The game starts the restricted PlugPlay and winebus services. XInput calls
answer that no controller is connected: without those answers, Wine's XInput
would look for controllers by itself. Keep the HID interface free of the XInput `IG_` marker.
After a successful buffer
barrier, unhandled device requests must still reach the server. Returning
success early previously left HidD_GetAttributes with an empty result.
Keep the public fork URL and revision consistent in [deps.json](deps.json)
and [wine-ps5.lock](../wine-ps5.lock).

1. Hold L3 + R3 with Voice-to-Text enabled. The 65 ms pulse bypasses Wine.
   If silent, check the active Edge profile, PS5 vibration intensity and
   the startup log `title pad compatible rumble rc=`. The launcher uses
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

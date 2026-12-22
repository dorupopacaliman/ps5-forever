# DualSense in WoW

**DualSense is the default when no controller preference is saved.**
XInput remains available as a fallback. The DualSense Edge passed the
input and rumble checks below.

## Using the controller

In the Forever menu over Battle.net, choose **Controller in WoW** and
**Touchpad mouse in WoW** before launching the game. Restart WoW after
changing either. Battle.net retains its pointer in all four combinations.

| Controller | Touchpad mouse on (default) | Touchpad mouse off |
| --- | --- | --- |
| XInput | Mouse gestures and click | Touchpad corners send numpad 7, 9, 1, 3 |
| DualSense | Mouse gestures and click, HID contacts suppressed; a two-finger press is WoW's touchpad button | WoW receives the touchpad button and up to two contacts |

WoW binds the touchpad button (PADBACK) to Focus UI. The PS5 keeps **Create**
for its capture menu, so WoW never sees that button.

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

ConsolePort was unavailable during testing. Verify its bindings, two-finger
tracking, motion, RGB, adaptive triggers, reconnects and backend 0 separately.
The Low pulse may have ended naturally before the zero command. An explicit
mid-effect stop and the High channel still need hardware verification.
Keep XInput available while testing.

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

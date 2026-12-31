# Forever Launcher

Run **Battle.net** and **World of Warcraft** on a jailbroken **PlayStation 5**.

Forever Launcher (`PPSA99030`) runs Battle.net and WoW through Wine, using
DirectX 12 on the PS5's own GPU, with 4K, HDR and frame generation. Pick the WoW
version in Battle.net: Retail, Classic, Classic Era, Anniversary and the Forever
beta are tested. PTR, beta and new versions are detected the same way but are
not tested.

> [!NOTE]
> Only World of Warcraft is supported, not other Battle.net games.

> [!WARNING]
> **Alpha software.** Expect bugs. Forever Launcher is not made, approved or
> supported by Blizzard Entertainment, Sony Interactive Entertainment or Valve.
> Using unofficial software with an online game is at your own risk.

[![Watch Forever Launcher running on PS5](https://img.youtube.com/vi/hlHsBxf-G6Y/maxresdefault.jpg)](https://www.youtube.com/watch?v=hlHsBxf-G6Y)

## What you need

- A **jailbroken PS5** that can run homebrew. Tested on firmware 5.50.
- **[ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus)**, in a
  version that lets apps use `/data`.
- **Free space** for the WoW versions you install: Classic needs about
  50–55 GB, Retail much more.
- A **Battle.net account** with an **authenticator** enabled.
- A **DualSense**. A USB keyboard and mouse also work.
- An **FTP server** on the console, only if you want to copy files by hand.

## Install

1. Download `PPSA99030.zip` from the
   [latest release](https://github.com/heydoru/ps5-forever/releases/latest).
2. Unzip it and copy the `PPSA99030` folder to a place ShadowMountPlus scans,
   such as `/data/homebrew/PPSA99030`. An external drive works too.
3. Let ShadowMountPlus register it, then start **Forever Launcher** from the
   home screen.

On the first start the app sets up its Windows files (a few minutes) and
restarts by itself. It then downloads and installs Battle.net. Sign in, choose
your WoW version, press **Install**, then **Play**.

### Copy WoW from a PC instead of downloading

1. Start Forever Launcher once so Battle.net is installed, then close it.
2. Copy your PC's `World of Warcraft` folder by FTP, including the hidden
   `.build.info` and `.product.db`, to:

   ```text
   /data/forever/prefix/drive_c/Program Files (x86)/World of Warcraft
   ```

   A Mac install works too; Battle.net swaps in the Windows files.
3. Start Forever Launcher. If Battle.net shows **Install**, use **Locate the
   game** and choose `C:\Program Files (x86)\World of Warcraft`. Battle.net
   downloads only what is missing.

## Signing in

Sign in with your **email and password** and choose the **code by email**
confirmation. Your account needs an authenticator. Google, Apple, Facebook,
Xbox, PlayStation and other third-party sign-ins do not work. Battle.net keeps
its own sign-in token, so you stay signed in.

## Controls

| Press | Does |
| --- | --- |
| **Options**, or **F12** on a keyboard | Opens the Forever menu (over Battle.net) |
| **L2** | Escape in Battle.net (closes dialogs and dropdowns) |
| **L3 + R3**, briefly | On-screen keyboard (it also opens by itself when you press a text box in Battle.net; in WoW when you open the chat with **L1 + R1 + down**, click a text box with the touchpad, or reach one with Focus UI). **R2** confirms; **Circle** closes it and removes what you typed |
| Hold **L3 + R3** | Voice-to-Text into WoW chat |
| Touchpad, one finger | Moves the mouse; press to click or drag |
| Touchpad, two-finger tap (or tap a second finger) | Right-click |
| Touchpad, two-finger swipe | Scrolls |
| Touchpad, press with two fingers | WoW's own touchpad button: Focus UI, with a game window open |

In WoW the controller uses WoW's own gamepad mode, on by default. WoW sees a
DualSense, with vibration. If it doesn't respond, try
`/console GamePadBackend 1` and restart WoW.

**Voice-to-Text:** hold L3 + R3 and speak into the DualSense microphone. A red
**Listening** panel shows while it records. Use **L1/R1** to change the channel
while speaking, while waiting for the text, or before sending: Say, Yell,
Party, Raid, Instance, Guild, Reply, then channels 1 to 5 (General, Trade...).
The next recording starts where your last message went, spoken or typed,
whispers included. If a chat box is
already selected, such as a whisper after picking a name, the text goes there
instead, until you press L1/R1. Reply stays as
"/r" text if nobody has whispered you yet. Short messages appear after you release the sticks. Once the
text is ready, **Cross** sends, **Circle** cancels, and **Square** opens the
keyboard to edit. The DualSense **Mute** button stops it from typing.
To help it spell names, list them in `C:\Forever\voice-words.txt` (one per line
or comma-separated; `#` starts a comment).

## Forever menu

Open it over Battle.net with **Options** or **F12**. Its title shows the
launcher's version; the PS5's own Information screen can keep showing the first
one you installed. At every start the launcher asks GitHub for a newer release.
If there is one it asks you: **Cross** updates, **Circle** closes the question
until the next start. It never installs anything by itself. From the menu you
can:

- **update the launcher**: the first row, only there when there is a newer
  release (see [Updating](#your-data-updates-and-uninstalling));
- manage **Addons** (below);
- turn **frame generation**, **HDR** and the **performance overlay** on or off;
- turn **Invert mouse scroll** on or off (USB mouse wheel; on by default);
- leave **Touchpad mouse in WoW** on for mouse gestures and clicks. Turn it off
  for addons that use the touchpad themselves: WoW and addons then get both
  touch contacts and every touchpad press. Battle.net keeps its mouse controls
  either way. Applies the next time WoW starts;
- turn **Voice-to-Text** on (first use downloads a 574 MB speech model; closing
  the menu cancels the download) and set its **language**: **Auto**, or
  **English** (most accurate for English);
- **Reset all settings** to the launcher's defaults, after a question: the
  settings in this menu (Voice-to-Text turns off) and WoW's graphics, sound,
  controller and accessibility settings, in every installed WoW version. Key
  bindings, macros and addons stay. This can't be undone;
- remove Battle.net, or remove and reinstall it; your games and settings stay;
- **Exit Battle.net** to close the app.

HDR changes apply the next time WoW starts; frame generation and the overlay
change right away.

If you minimize Battle.net, an **Open Battle.net** button appears on the empty
desktop. Click it to bring Battle.net back.

### Addons

Open **Addons** before pressing Play. The list is on the left; the version,
source, last update and description of the selected addon are on the right.
**L1/R1**, **Left/Right** or a click switch between Installed, Find and ZIP
files, **Up/Down** or the **right stick** move through the list, **L3** goes
to its top, and from there to its end, **L2/R2** pick the WoW version. **Cross** opens or installs, **Square** updates, **Triangle**
updates all, **R3** removes. Addons with an update are at the top of Installed.
Changes load the next time WoW starts, or after `/reload`.

What an addon from Find requires is installed with it when Find has exactly one
addon for it and nothing is replaced. With a ZIP file or a GitHub link you install it
yourself; the Installed tab says what is missing. Press
**Cross** on an addon with modules, such as Improved Forever, to choose them.

**Find:** the first row is for searching and for adding from GitHub. Type part
of a name or description, or `owner/repo` or a GitHub link. **Triangle** brings
you there from anywhere in the list. Find covers
[Forever's GitHub addon catalogue](https://github.com/heydoru/github-wow-addon-catalogue)
(a fork of [bizkut's](https://github.com/bizkut/github-wow-addon-catalogue),
based on [layday's](https://github.com/layday/github-wow-addon-catalogue)),
WoWInterface and Tukui, for Retail, Classic, Anniversary, Classic Era and
Forever. Addons that are only on CurseForge can't be installed from Find; use a
ZIP file.

**ZIP files:** copy addon ZIPs by FTP to
`/data/forever/prefix/drive_c/Forever/Addons/ZIP`, or put them on a USB drive (FAT32
or exFAT), not inside a folder. Open the **ZIP files** tab, which lists both, and
press Cross. You see the addon, its version and what it replaces before anything
is installed. A ZIP whose addon is installed says **Installed**; **R3** deletes the
ZIP file, not the addon. Files on a USB drive are only read, never changed. Files that don't belong in an addon and addons for another WoW
version are refused. The ZIP stays where it is. An addon with a known source
gets updates like any other; when version numbers can be compared, a lower one is
skipped. Without a known source, copy a newer ZIP.

**Wago** addons need the addon manager key Wago gives its
[Patreon supporters](https://addons.wago.io/patreon), not the API key from
your Wago account page. Press Cross on an addon that says **Wago key required**
to type it, or save it as the first line of `C:\Forever\Addons\wago-key.txt` and
choose **Read from file**. A saved key can be changed or removed at the end of
the **Installed** tab. Few addons are only on Wago; most need no key.

## Frame generation

Frame generation adds generated frames between the ones WoW draws, for smoother
motion at up to 120 Hz. It is **on by default** (2x):

- With your own **`Lossless.dll`** from
  [Lossless Scaling](https://store.steampowered.com/app/993090/Lossless_Scaling/)
  (3.2.2.0) copied to `/data/forever/prefix/drive_c/Lossless.dll`, it uses
  Lossless Scaling. The file is never included or downloaded.
- Otherwise it uses **AMD FSR 3**, which needs nothing extra.

With VRR set to **Automatic** in the PS5's settings and an HDMI 2.1 VRR
display, WoW runs with variable refresh. The game asks for 120 Hz and falls
back to 60 Hz if the display can't.

Fine-tune it in `/data/forever/prefix/drive_c/wineps5-fg.txt`; changes apply
within a second while the game runs:

```text
fg=on method=auto mult=2 flow=1.0
```

| Option | Values |
| --- | --- |
| `fg` | `on`, `off`, or `auto` (only while WoW is below 70 fps) |
| `mult` | `2`, `3` or `4` frames shown per frame drawn |
| `flow` | `0.25`–`1.0`; lower is cheaper (Lossless Scaling only) |
| `method` | `auto`, `lossless` or `fsr3` |

The overlay's settings are in `wineps5-hud.txt` next to it (`hud=on|off`,
`pos=tl`, `scale=2`).

## WoW settings

A WoW version without its own `WTF/Config.wtf` starts with settings for the
base PS5: 4K at half render scale, HDR on, controller on. After that they are
yours: change anything you like, for example on a PS5 Pro. The launcher never
overwrites them by itself; the HDR menu switch changes only `HDROutput`.

Higher settings need more memory. If WoW freezes in crowded places, close it and
use **Reset all settings** in the Forever menu to go back to the base settings.

Only `C:\Program Files (x86)\World of Warcraft` is scanned automatically. WoW
installed elsewhere still launches from Battle.net, but gets no preset,
Addons or direct start.

**Start one version directly:** put its folder name (for example
`_classic_era_` or `_retail_`) in `/data/homebrew/PPSA99030/wine/direct-game`
and start the app. The file is used once. If that version isn't installed,
Battle.net opens instead.

## Your data, updates and uninstalling

Everything that is yours (Battle.net, WoW, settings, `Lossless.dll`, shader
cache) lives in **`/data/forever`**. The app folder holds only the app.

- **Update:** from 2.0.4 on, choose **Update to …** in the Forever menu, or
  **Update** when the launcher asks at its start. It downloads what changed, or
  the whole app (about 400 MB) when that is not possible, checks it, closes Battle.net and restarts the
  launcher. If the PS5 turns off meanwhile, start the launcher again: it
  finishes the update or stays on the old version.
- **Update by hand:** close the app and replace only the `PPSA99030` app folder.
  Don't delete `/data/forever`. Do this too if a new version doesn't start.
- The first start after an update checks the Windows files once, which takes
  15–20 seconds.
- **Uninstall:** delete the app, then `/data/forever` to remove Battle.net,
  WoW and settings.

Treat `/data/forever` as private. Don't share registry files, browser
profiles, account files or saved credentials, and check logs and screenshots
before posting them.

## Known limitations

- **Exit Game takes about 15 seconds.** WoW keeps showing its last frame while
  it shuts down, so it can look frozen, but the app closes to the PS5 home
  screen on its own. Most of that time is WoW's own shutdown. About 4–5 seconds
  of it is WoW sending its last telemetry reports to Blizzard, with a pause of
  about 3 seconds between reports. Traces showed the network and Wine are fast
  here: each report connects in under 50 ms and finishes in under 0.25 s. It is
  not yet known whether the pause is intended or a wait that doesn't wake up
  under Wine. Blocking the telemetry server makes exit slower (11–13 s of
  waiting instead of 4–5 s), so don't block it.
- **Leave WoW with Log Out or Exit Game, not by closing the app.** WoW saves
  your settings, key bindings and addon data when you log out or exit. If you
  close Forever Launcher from the PS5 home screen while WoW is running, changes
  made since you logged in are lost.
- Only the `C:` and `W:` drives work inside Wine; `Z:` and network shares don't.

## Troubleshooting

- **"Forever Launcher can't write to …"**: the app repairs permissions under
  `/data/forever` by itself. If the message stays, set `/data/forever` and
  everything in it to `777` by FTP, then start the app again.
- **"Forever Launcher cannot use /data" (error 2 or 30)**: update
  ShadowMountPlus to a version that lets apps use `/data`.
- **Sign-in fails**: use the email code and check that an authenticator is
  enabled. Third-party sign-in doesn't work.
- **Battle.net shows only about 17 GB free**: restart the app so it can start
  its updated file helper. The kernel log says `wine: title disk space
  source=broker` when the real free space is used.
- **Frame generation does nothing**: check that `wineps5-fg.txt` says `fg=on`.
  The performance overlay shows `FG LOSSLESS` or `FG FSR3` when it runs.
- **Logs**: the console's kernel log (port 3232) shows what the app is doing.
  WoW's own logs are in `World of Warcraft/_<version>_/Logs`.

## Building from source

The release is built by
[`ps5/release/build-linux.sh`](ps5/release/build-linux.sh) in a pinned Docker
container, from the sources pinned in
[`ps5/release/deps.json`](ps5/release/deps.json), and published to GitHub by
hand. See [BUILDING.md](ps5/release/BUILDING.md).

## Credits

Forever Launcher is built on the work of many projects. Thank you to all of
them. Licences and details are in [NOTICE.md](NOTICE.md).

- [Proton](https://github.com/ValveSoftware/Proton) by Valve: the base this project starts from.
- [Wine](https://www.winehq.org/): runs Windows programs (LGPL-2.1-or-later).
- [vkd3d-proton](https://github.com/HansKristian-Work/vkd3d-proton) by Hans-Kristian Arntzen
  and contributors: DirectX 12 on Vulkan (upstream LGPL-2.1-or-later;
  this frame-generation build GPL-3.0-or-later).
- [DXVK](https://github.com/doitsujin/dxvk) by Philip Rebohle and contributors: DXGI (zlib).
- [Mesa](https://mesa3d.org/) and its RADV Vulkan driver (MIT).
- [PS5_Mesa](https://github.com/mihawk-99/PS5_Mesa), [PS5_Vulkan](https://github.com/mihawk-99/PS5_Vulkan)
  and [PS5_PayloadSDK](https://github.com/mihawk-99/PS5_PayloadSDK) by mihawk-99: RADV, Vulkan
  and the SDK on PS5.
- [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) by John Törnblom.
- [Eden](https://eden-emu.dev/) emulator: the frame-generation port this project adapts (GPL-3.0-or-later).
- [ProsperoEden](https://github.com/blackbearreloaded/ProsperoEden): frame generation on PS5.
- [ps5-framegen](https://github.com/swordpdf/ps5-framegen) by swordpdf: FSR 3 frame generation host
  (GPL-3.0-or-later), with AMD [FidelityFX](https://gpuopen.com/fidelityfx-super-resolution-3/) shaders (MIT).
- [lsfg-vk](https://github.com/PancakeTAS/lsfg-vk) by PancakeTAS: the Vulkan Lossless Scaling frame-generation
  code that Eden's port builds on (GPL-3.0-or-later).
- [Lossless Scaling](https://store.steampowered.com/app/993090/Lossless_Scaling/) by THS: frame-generation shaders,
  used only from your own copy.
- [whisper.cpp](https://github.com/ggml-org/whisper.cpp) and OpenAI's Whisper models: Voice-to-Text (MIT).
- [AddonForge](https://github.com/Topher121/AddonForge): the addon manager (MIT).
- [FreeType](https://freetype.org/), [GnuTLS](https://www.gnutls.org/),
  [Nettle](https://www.lysator.liu.se/~nisse/nettle/), [libtasn1](https://www.gnu.org/software/libtasn1/)
  and the [pacbrew](https://github.com/OpenAGC/pacbrew-repo) recipes that build them.
- [ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus) by drakmor,
  [ProsperoStore](https://github.com/blackbearreloaded/ProsperoStore) and the
  [PS5 homebrew catalog](https://github.com/blackbearreloaded/ps5-homebrew-catalog).
- Noto and Droid fonts (OFL / Apache-2.0) and Mozilla's root certificates (MPL-2.0).
- Mihawk's earlier Forever Launcher: generated placeholder artwork and runtime icon extraction (MIT).
- [stb_image](https://github.com/nothings/stb) by Sean Barrett and contributors: PNG decoding (MIT or public domain).
- bizkut's [ps5-forever](https://github.com/bizkut/ps5-forever): the original Forever Launcher this repository continues.

## Licence

Forever Launcher is licensed under the [GNU General Public License v3.0 or later](LICENSE).
Third-party components keep their own licences; see [NOTICE.md](NOTICE.md).

World of Warcraft, Battle.net and Blizzard are trademarks of Blizzard Entertainment, Inc.
PlayStation and PS5 are trademarks of Sony Interactive Entertainment Inc. All other
trademarks belong to their owners.

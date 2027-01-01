# Forever Launcher

Play **World of Warcraft** on a jailbroken **PS5** through Battle.net and Wine,
with DualSense support, HDR and frame generation.

Choose your WoW version in Battle.net. Other Battle.net games are not supported.

> Forever Launcher is an unofficial community project, not affiliated with
> Blizzard, Sony or Valve. Use it with an online game at your own risk.

[![Watch Forever Launcher running on PS5](https://img.youtube.com/vi/hlHsBxf-G6Y/maxresdefault.jpg)](https://www.youtube.com/watch?v=hlHsBxf-G6Y)

## What you need

- A jailbroken PS5 on firmware **5.50 to 14.42**, with an ELF loader on port 9021.
- [kstuff-ng](https://github.com/EchoStretch/kstuff-ng/releases) and
  [ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus/releases).
- A Battle.net account with an authenticator enabled.
- A DualSense. A USB keyboard and mouse also work.
- Enough free space for WoW. Classic needs about 50–55 GB, Retail much more.

## Install

1. Download `PPSA99030.zip` from the
   [latest release](https://github.com/heydoru/ps5-forever/releases/latest).
2. Unzip it and copy the `PPSA99030` folder to `/data/homebrew/` or another
   homebrew folder. An external drive works too.
3. Wait until ShadowMountPlus has added it, then start **Forever Launcher**
   from the PS5 home screen.

The first setup takes a few minutes. The launcher restarts by itself and
installs Battle.net.

Sign in with your **email and password**. If asked for a code, choose
**Email a code**, click a code box and enter the newest code you receive.
Third-party sign-ins do not work.

Choose your WoW version, press **Install**, then **Play**. Keep the default
installation folder so the launcher can find your game and manage addons.

`C:\Program Files (x86)\World of Warcraft`

<details>
<summary>Copy WoW from a PC or Mac instead of downloading it</summary>

After Battle.net is installed, close Forever Launcher. Copy your entire
`World of Warcraft` folder by FTP, including the hidden `.build.info` and
`.product.db` files, to:

```text
/data/forever/prefix/drive_c/Program Files (x86)/World of Warcraft
```

Start Forever Launcher again. If Battle.net shows **Install**, choose
**Locate the game** and select the default folder above. Battle.net downloads
any missing Windows files.

</details>

**When you finish playing, use Log Out or Exit Game in WoW.** Closing the app
from the PS5 home screen can lose changes to settings, bindings and addon data.
Exit Game can take about 15 seconds. The picture may stay still while you wait.

## Controls

| Button | Action |
| --- | --- |
| Options or F12 in Battle.net | Open the Forever menu |
| L2 in Battle.net | Escape |
| Touchpad, one finger | Move the pointer. Press to click or drag |
| Touchpad, two-finger swipe | Scroll |
| Two-finger press in Battle.net | Right-click |
| Two-finger tap in WoW | Right-click |
| Two-finger press in WoW | Focus UI |
| L1 + R1 + Down in WoW | Open chat |
| Tap L3 + R3 | Open the on-screen keyboard |
| Hold L3 + R3 in WoW | Voice-to-Text, when enabled |

The keyboard also opens when you select a text box. **R2** confirms.
**Circle** cancels what you typed.

If the controller doesn't respond in WoW, try `/console GamePadBackend 1`
and restart the game.

## Forever menu

Press **Options** or **F12** in Battle.net, before starting WoW.

### Addons

Open **Addons** and choose your WoW version with **L2/R2**.
Switch tabs with **L1/R1**.

- **Find** searches by name or description. You can also enter a GitHub
  link or `owner/repo`.
- **Installed** lets you update or remove addons and see missing dependencies.
- **ZIP files** installs addons from the root of a FAT32 or exFAT USB drive,
  or from `/data/forever/prefix/drive_c/Forever/Addons/ZIP` by FTP.

For addons available only on CurseForge, use a ZIP file. Wago addons require
a [Wago addon manager key](https://addons.wago.io/patreon).

### Voice-to-Text

Turn it on and leave the menu open while it downloads the 574 MB speech model.

In WoW, hold **L3 + R3** and speak into the DualSense microphone.
Release to finish. Check the chat channel before sending.

**L1/R1** changes the channel. **Cross** sends, **Square** edits and
**Circle** cancels.

### Graphics and settings

New WoW installations start with 4K output at half render scale, HDR and
controller support. Existing settings are kept.

Frame generation is on by default at 2× using AMD FSR 3. For Lossless Scaling,
copy your own `Lossless.dll` from
[Lossless Scaling 3.2.2.0](https://store.steampowered.com/app/993090/Lossless_Scaling/)
to `/data/forever/prefix/drive_c/Lossless.dll`.

The menu also lets you change HDR, the performance overlay and touchpad
controls. HDR and touchpad changes apply the next time WoW starts.

[More options](ADVANCED.md): frame generation, voice, starting one WoW version
directly, logs.

If higher graphics settings cause freezes, try **Reset all settings**.
This resets the launcher and WoW's graphics, sound, controller and accessibility
settings across all installed versions. Bindings, macros and addons stay.
The reset cannot be undone.

## Updates and your data

The launcher offers updates at startup. You can also update from the
Forever menu. Its title shows your installed version.

**Keep `/data/forever`.** It contains Battle.net, WoW, addons and settings.

- **Manual update:** close the launcher and replace only the `PPSA99030`
  app folder with the latest release. Do this if the launcher cannot start
  or update itself. If an old installation still has `wine/prefix` inside
  the app folder, back it up first.
- **Repair Battle.net:** choose **Reinstall Battle.net** in the Forever
  menu. Your games and their settings stay.
- **Uninstall:** remove the app. Delete `/data/forever` only if you also
  want to remove your games and settings.

Keep `/data/forever` private. Check logs and screenshots for account
information before sharing them.

## Credits and licence

Based on [bizkut's original Forever Launcher](https://github.com/bizkut/ps5-forever)
and made possible by Wine, Proton, Mesa, DXVK, vkd3d-proton, AddonForge, John
Törnblom's PS5 payload SDK, mihawk-99's PS5 graphics work, ShadowMountPlus by
drakmor and many others.

[Build instructions](ps5/release/BUILDING.md) ·
[Credits and third-party licences](NOTICE.md) ·
[GPL v3.0 or later](LICENSE)

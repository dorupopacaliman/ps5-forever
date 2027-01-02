# Advanced options

Everything here is optional. See the [README](README.md) to install and play.

## Frame generation

Edit `/data/forever/prefix/drive_c/wineps5-fg.txt`. Changes apply within a
second while the game runs:

```text
fg=on method=auto mult=2 flow=1.0
```

| Option | Values |
| --- | --- |
| `fg` | `on`, `off`, or `auto` (only while WoW is below 70 fps) |
| `mult` | `2`, `3` or `4` frames shown per frame drawn |
| `flow` | `0.25`–`1.0`; lower is cheaper (Lossless Scaling only) |
| `method` | `auto`, `lossless` or `fsr3` |

The performance overlay shows `FG LOSSLESS` or `FG FSR3` while it runs. Its own
settings are in `wineps5-hud.txt` in the same folder (`hud=on|off`, `pos=tl`,
`scale=2`).

For variable refresh, set VRR to **Automatic** in the PS5's settings and use an
HDMI 2.1 VRR display. The game asks for 120 Hz and falls back to 60 Hz.

## Voice-to-Text

- **Names:** list them in `C:\Forever\voice-words.txt`, one per line or separated
  by commas. `#` starts a comment.
- **Channels:** L1/R1 goes through Say, Yell, Party, Raid, Instance, Guild, Reply
  and channels 1 to 5. The next recording starts where your last message went,
  whispers included. If a chat box is already open, the text goes there.
- **Language:** choose **Auto** or **English** in the Forever menu. English is the
  most accurate for English.
- The DualSense **Mute** button stops it from typing.

## Addons

- Find covers
  [Forever's GitHub catalogue](https://github.com/heydoru/github-wow-addon-catalogue)
  (a fork of [bizkut's](https://github.com/bizkut/github-wow-addon-catalogue),
  based on [layday's](https://github.com/layday/github-wow-addon-catalogue)),
  WoWInterface and Tukui.
- Addons can need others. Find installs those with them when the match is clear;
  for ZIP files and GitHub links, the Installed tab shows what is missing.
- Changes load the next time WoW starts, or after `/reload`.
- **Wago key:** use the addon manager key from Wago's Patreon, not the API key from
  your account page. Type it when asked, or save it as the first line of
  `C:\Forever\Addons\wago-key.txt` and choose **Read from file**.
- **Addons that use the touchpad:** turn off **Touchpad mouse in WoW** in the
  Forever menu.

## Start WoW automatically

In the Forever menu, press **Start WoW automatically** until it shows the version
you want. It lists the installed versions of Forever, Retail, Classic, Classic Era
and Anniversary. From the next start of the launcher, that version starts by
itself once Battle.net has signed in, its page is open and the game is ready,
after a countdown of five seconds. Press **L1** during the countdown to stay in
Battle.net this time.

**Only WoW Forever has been tested.** The other versions should work the same way.
If Battle.net starts a different one, the launcher stops it. To play another
version, press L1 during the countdown, or restart the launcher.

It waits while the Forever menu is open, while addons or the speech model are
being installed, and until Battle.net says the game is up to date. Opening another
game's page in Battle.net cancels it. It tries once; if WoW doesn't start, press
**Play**.

## Start one WoW version directly

Put its folder name, for example `_classic_era_` or `_retail_`, in
`/data/homebrew/PPSA99030/wine/direct-game` and start the app. The file is used
once. If that version isn't installed, Battle.net opens instead.

## WoW in another folder

WoW outside `C:\Program Files (x86)\World of Warcraft` still starts from
Battle.net, but without the default settings, Addons or a direct start. Only the
`C:` and `W:` drives work.

## Logs

The console's kernel log (port 3232) shows what the app is doing. WoW's own logs
are in `World of Warcraft/_<version>_/Logs`. Check them for account information
before you share them.

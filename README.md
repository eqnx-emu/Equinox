<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="resources/img/equinox_logo_dark.png">
    <img alt="Equinox" src="resources/img/equinox_logo_light.png" width="420">
  </picture>
</p>

Equinox is a game streaming client for the Nintendo Switch. It is built to pair with
[Solstice](https://github.com/eqnx-emu/Solstice), and it also works with
[Sunshine](https://github.com/LizardByte/Sunshine).

![The PC screen of Equinox, with the games of a PC](site/assets/home.webp)

> [!NOTE]
> Equinox is an unofficial fork of [Moonlight-Switch](https://github.com/XITRIX/Moonlight-Switch)
> by XITRIX, itself a port of the [Moonlight Game Streaming Project](https://github.com/moonlight-stream).
> Most of the streaming client comes from those projects. Equinox is not affiliated with or
> endorsed by their authors. See [Credits](#credits).

## What Equinox adds

- **Connection test.** Measures latency and download speed to the host, then streams at
  increasing bitrates to find the highest one your network and console sustain. The stream
  is shown in a preview while the test runs.
- **Recommended settings in one click.** After the test, Equinox suggests a bitrate,
  resolution and frame pacing based on the results and applies them.
- **Your PCs.** Each paired host shows its status (online, asleep, out of reach) and the game
  running on it, so you can resume straight away.
- **Solstice support.** Uses Solstice's speed test endpoint when the host offers it, and
  falls back cleanly on Sunshine.
- **In-app updates.** Checks for new releases and installs them when Equinox runs as an NRO
  from the SD card.
- **New look.** One screen, with its own color, for PC games, each console, settings and more.
  L and R move between them.
- **Home.** Equinox opens on the last game you played. Press A to continue it. Your
  favorite games follow, from every PC, this Switch and every emulator.
  Press Y on a game to add it.
- **Retro games.** Play your own Super Nintendo, Game Boy Advance, Game Boy, Game Boy Color,
  NES, PlayStation, Mega Drive, Master System and Game Gear games from the SD card, next to your PC games. See [Retro games](#retro-games).

# Installing

1. Download the latest Equinox [release](https://github.com/eqnx-emu/Equinox/releases).
2. Copy `Equinox.nro` to `sdmc:/switch/Equinox/`.
3. Open the Homebrew Menu through *title redirection* (hold R while launching a game), so
   Equinox gets full RAM access.
4. Launch Equinox.

Settings are stored in `sdmc:/switch/Moonlight-Switch/settings.json`, the same place
Moonlight-Switch uses, so existing pairings and favorites carry over.

> [!TIP]
> High bitrates, especially at 1080p, may need the console's CPU/GPU overclocked. See
> [sys-clk](https://github.com/retronx-team/sys-clk). Overclocking is at your own risk.
> With sys-clk 2.0.1 or later installed, *Settings > Video > Advanced > Overclock while
> streaming* raises the clocks only while a game streams. It is off by default.

## Controls

### Touch and mouse
- Touch the screen to move the cursor, tap to left click, scroll with two fingers.
- While touching the screen, ZR and ZL act as left and right mouse buttons, and the sticks
  act as a scroll wheel.
- USB mice work too.

### Keyboard
Tap the screen with three fingers to open the on-screen keyboard. USB keyboards work too.

### Gamepad
By default the Switch controller is mapped as an Xbox 360 controller (A/B and X/Y swapped).
The mapping can be changed in Settings.

Up to 5 controllers are supported, including handheld mode and single Joy-Cons.

### Motion controls
Configure the host to see the controller as a DualShock 4 to use the gyroscope and
accelerometer. Only player 1 is supported.

### In-game overlay
Press − and + together, or hold Esc on a keyboard. The combination and hold time can be
changed in Settings.

## Retro games

Equinox can also run games on the console itself:

| Console | Folder | Files | Emulator |
|---|---|---|---|
| Super Nintendo | `snes` | `.sfc`, `.smc`, `.zip`, `.7z` | [snes9x](https://github.com/eqnx-emu/equinox-snes9x) |
| Game Boy Advance | `gba` | `.gba`, `.zip`, `.7z` | [mGBA](https://github.com/eqnx-emu/equinox-mgba) |
| Game Boy / Color | `gbc` | `.gbc`, `.gb`, `.zip`, `.7z` | [Gambatte](https://github.com/eqnx-emu/equinox-gambatte) |
| NES (Nintendo Entertainment System) | `nes` | `.nes`, `.zip`, `.7z` | [FCEUmm](https://github.com/eqnx-emu/equinox-fceumm) |
| PlayStation | `ps1` | `.cue`, `.chd`, `.pbp`, `.m3u`, `.iso` | [PCSX ReARMed](https://github.com/eqnx-emu/equinox-pcsx-rearmed) |
| Mega Drive | `md` | `.md`, `.gen`, `.smd`, `.bin`, `.zip`, `.7z` | [Genesis Plus GX](https://github.com/eqnx-emu/equinox-genesis-plus-gx) |
| Master System | `sms` | `.sms`, `.zip`, `.7z` | [Genesis Plus GX](https://github.com/eqnx-emu/equinox-genesis-plus-gx) |
| Game Gear | `gg` | `.gg`, `.zip`, `.7z` | [Genesis Plus GX](https://github.com/eqnx-emu/equinox-genesis-plus-gx) |

1. Open **Emulators**, pick the console and choose **Add**. Equinox downloads the
   emulator to `sdmc:/equinox/emulators/<folder>/`.
2. Copy your own game files to `sdmc:/equinox/roms/<folder>/`, loose or in folders up to
   three levels deep (one folder per game, or `Hacks/`, `USA/RPG/`).
3. Go back to the console's screen to see your games. Covers are fetched on their own.

Saves and save states live in `sdmc:/equinox/saves/<folder>/` and
`sdmc:/equinox/states/<folder>/`. Games can be added to Home with Y, like PC games. Removing the console keeps your games, saves
and covers on the SD card. Equinox does not provide games or BIOS files.

Mega Drive, Master System and Game Gear share one emulator, but each console is added on
its own and keeps its own folders. A Mega Drive `.bin` goes in `roms/md/`; PlayStation
never lists `.bin` files on their own. Sega CD and 32X are not supported.

PlayStation games are disc images: keep a `.cue` next to its `.bin` tracks, and list the
discs of a multi-disc game in an `.m3u` to swap them from the pause menu; the game then
shows once, as the `.m3u`, not once per disc it lists. `.zip` and `.7z`
are not read; `.chd` saves space instead. Put the BIOS (`scph5501.bin` and the like) in
`sdmc:/equinox/bios/`; without one the emulator uses its built-in BIOS, which runs most
games but not all. Discs are too big to identify by checksum on the console, so their
covers and details are found by file name.

## Games on the Switch

The **Switch** screen lists the games installed on the console and opens them, which closes Equinox.
It changes nothing on the console. Press Y on a game to add it to Home. The shortcuts Equinox makes are left out.

## Ports

The **Ports** screen installs, opens, updates and removes a short list of games ported to the
Switch, downloaded from the [Homebrew App Store](https://hb-app.store). Some are ready to play;
others need the files of a game you own, and the screen says which files and where to copy them.
Equinox does not provide those files. Removing a port keeps them, and your saves, on the SD card.

Each port keeps its author's license. Most ports return to the Homebrew Menu, not to Equinox.

## Shortcuts on the HOME Menu

Equinox can put a PC game, an emulator's game or a port on the Switch's HOME Menu, with its cover
as the icon (a port keeps its own). Choose *Create shortcut* in the options of the game, in its room, or press X on it in
Home. Making the same shortcut again replaces it.

Leaving a game of an emulator goes to Equinox, and leaving Equinox goes to the HOME Menu.
A port is opened without Equinox.

The shortcut of a PC game passes these arguments to Equinox:
- `--ip`: IP address of the host
- `--appid`: ID of the game
- `--appname`: the game's name, without spaces

Example: `--ip=192.168.1.101 --appid=1233211234 --appname=Steam`

## Languages

Equinox follows the console's system language. English and Brazilian Portuguese are
complete. German, Spanish, French, Italian, Japanese, Korean, Russian and Chinese
(Simplified and Traditional) come from Moonlight-Switch and miss the strings Equinox added,
which show in English.

Translations live in `resources/i18n/<language>/main.json`. Pull requests are welcome.

## Build

```bash
git clone https://github.com/eqnx-emu/Equinox.git --recursive
cd Equinox
```

### Switch

With Docker (no local devkitPro needed):

```bash
docker compose run --rm switch
```

The `.nro` is written to `build/docker/Equinox.nro`.

Or with a local [devkitPro](https://devkitpro.org/wiki/Getting_Started) setup:

```bash
cmake -B build/switch -DPLATFORM_SWITCH=ON -DUSE_DEKO3D=ON
make -C build/switch Moonlight.nro -j$(nproc)
```

#### Tailscale (prototype)

`-DEQX_TAILSCALE=ON` builds in a Tailscale client, so a PC is reached at its tailnet
address or name from anywhere. It links the engine of [tailscale-nx](https://github.com/eqnx-emu/tailscale-nx)
as a prebuilt library of a fixed version and SHA-256 (no Rust needed); a local package from
its `make embed-lib` goes in with `-DEQX_TAILSCALE_URL=file:///path/to/tailscale-nx-embed-<version>.tar.gz`.
It runs while Settings > System > "Play away from home" is on, where the console signs in
with a link or QR code; see [app/src/tailscale/tailscale.cpp](app/src/tailscale/tailscale.cpp).
Off by default. "Sign out" deletes the console's keys from the SD card, but the tailnet still
lists the console: remove it in the Tailscale admin console. When the tailscale-nx sysmodule
runs (checked at start, every 5 s while running and on the settings screen), Equinox uses it
instead and stops its own.

### Windows (development only)

The Windows build exists to test the interface without a console; it is not a release
target. It uses MSYS2 under `C:\msys64` and DirectX 11.

Install the packages from a UCRT64 shell:

```bash
pacman -S --needed --noconfirm \
  mingw-w64-ucrt-x86_64-gcc \
  mingw-w64-ucrt-x86_64-cmake \
  mingw-w64-ucrt-x86_64-ninja \
  mingw-w64-ucrt-x86_64-pkgconf \
  mingw-w64-ucrt-x86_64-ffmpeg \
  mingw-w64-ucrt-x86_64-curl \
  mingw-w64-ucrt-x86_64-mbedtls \
  mingw-w64-ucrt-x86_64-jansson \
  mingw-w64-ucrt-x86_64-libpng \
  mingw-w64-ucrt-x86_64-opus \
  mingw-w64-ucrt-x86_64-expat \
  mingw-w64-ucrt-x86_64-zstd   mingw-w64-ucrt-x86_64-libarchive
```

Then build (add `--run` to start the app):

```bash
scripts/windows-dev.sh
```

The executable, its DLLs and the `resources` folder end up in `build/windows-ucrt64`.

### Tests

Unit tests use doctest and build on the host (UCRT64 shell on Windows):

```bash
cmake -S tests -B build/tests -G Ninja
cmake --build build/tests
```

### Logo

`python art/logo/render_logo.py` (needs Pillow and fonttools) draws the logo and writes every file
that uses it: `art/logo/equinox.svg`, the console icon, the shortcuts' default icon, the PNGs in
`resources/img` and the site's logos.

## Credits

Equinox exists thanks to:

- [XITRIX](https://github.com/XITRIX) and [Moonlight-Switch](https://github.com/XITRIX/Moonlight-Switch),
  the app Equinox is forked from.
- The [Moonlight](https://github.com/moonlight-stream) team and
  [moonlight-common-c](https://github.com/moonlight-stream/moonlight-common-c).
- [Rock88](https://github.com/rock88) and [Moonlight-NX](https://github.com/rock88/moonlight-nx),
  where much of the original streaming code came from.
- [Xfangfang](https://github.com/xfangfang) for maintaining the
  [Borealis](https://github.com/xfangfang/borealis) UI library, created by Natinusala.
- [Averne](https://github.com/averne) for the NVDEC implementation in
  [FFmpeg](https://github.com/averne/FFmpeg).
- [Cooler3D](https://github.com/Cooler3Ds) for help with the deko3d renderer and performance.
- The forwarder installer is adapted from [sphaira](https://github.com/ITotalJustice/sphaira).
- The torrent engine is ported from [PiPEnx](https://github.com/i3sey/pipensx); see
  [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- The optional Tailscale client is [tailscale-nx](https://github.com/UnderwaterOverground/tailscale-nx)
  by UnderwaterOverground (engine BSD-3-Clause, socket layer GPL-2.0-or-later), built from
  [our fork](https://github.com/eqnx-emu/tailscale-nx); its package carries the notices.
  Its sign-in QR code is drawn with Project Nayuki's
  [QR Code generator library](https://www.nayuki.io/page/qr-code-generator-library) (MIT,
  [extern/qrcodegen](extern/qrcodegen/LICENSE)).
- [ForTheUsers](https://fortheusers.org) for the Homebrew App Store, where the ports come from.
  Its repository's content is under CC BY-SA.
- Console icons are from the RetroSystem theme of
  [libretro/retroarch-assets](https://github.com/libretro/retroarch-assets), licensed under
  [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
- The photos of the consoles are by Evan-Amos, in the public domain, from Wikimedia Commons:
  [Super Nintendo](https://commons.wikimedia.org/wiki/File:SNES-Mod1-Console-Set.jpg) (background removed for Equinox),
  [Game Boy Advance](https://commons.wikimedia.org/wiki/File:Nintendo-Game-Boy-Advance-Purple-FL.png),
  [Game Boy Color](https://commons.wikimedia.org/wiki/File:Nintendo-Game-Boy-Color-FL.png) (modified by Gunnar.offel) and
  [PlayStation](https://commons.wikimedia.org/wiki/File:PSX-Console-wController.png).

The Switch deko3d upscaling path includes AMD FidelityFX Super Resolution 1.0 EASU and RCAS
code translated from the MIT-licensed
[GPUOpen FidelityFX-FSR](https://github.com/GPUOpen-Effects/FidelityFX-FSR) reference
implementation. Copyright (c) Advanced Micro Devices, Inc. All rights reserved.

## License

See [LICENSE](LICENSE).

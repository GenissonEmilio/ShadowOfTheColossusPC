# Shadow of the Colossus PC

![Looping pixel-art animation: Wander raises the Ancient Sword from Agro's back toward a colossus, then drives it into the sigil on Valus's head](docs/shadow-of-the-colossus-banner.gif)

An independent PC port of the **North American SCUS-97472** and
**European PAL SCES-53326** PS2 editions with a Linux and Windows launcher
and a local recompiler. See the [PAL compatibility details](docs/PAL-SUPPORT.md).
Built on [Celosia](https://github.com/HenryKun55/celosia) and
[PS2Recomp](https://github.com/ran-j/PS2Recomp).

[![Discord community / Comunidade no Discord](docs/discord-community.svg)](https://discord.gg/8HuP8yUJCB)

Join our [Discord community](https://discord.gg/8HuP8yUJCB) for project news,
support, and bug reports in English and Brazilian Portuguese.
Participe da [comunidade no Discord](https://discord.gg/8HuP8yUJCB) para acompanhar
novidades, tirar dúvidas e relatar bugs em português ou inglês.

## Donations or funding
Donation to help with the project's development: [Donation](https://link.mercadopago.com.br/apoieodesenvolviment)

## Android mobile support

The **Android ARM64 port** runs on Android 9 or later with
OpenGL ES 3.0. It includes a mobile launcher, customizable touch controls, a
swipe camera, and **Adaptive fullscreen**, which shows more of the scene at
the sides while preserving the vertical framing and interface proportions.

Install the signed [Android 0.2.2 ARM64 APK](https://github.com/GenissonEmilio/ShadowOfTheColossusPC/releases/tag/android-v0.2.2).
Select **Import ISO** with your own North American **SCUS-97472** disc image
and let the phone prepare the game. Select **Play** when preparation finishes.
Later launches reuse the prepared runner offline. The Android 0.2.1 APK in the
desktop releases uses a separately prepared `.sotcplay` bundle.
[Android setup guide](PS2Recomp/android/README.md#playing-on-android)

Tap **Map** for the original PS2 Start action and **Menu** for the port settings
available through F1 on desktop. The Android launcher and port menu offer
**Português**, **English**, **日本語**, and **Español**. These interface settings
leave the campaign language as provided by the disc.
[Graphics settings and 17 campaign achievements](PS2Recomp/android/README.md#port-options)
[Android controls and options](PS2Recomp/android/README.md#controls)

<img width="2772" height="1280" alt="Screenshot_2026-12-23-14-41-05-325_com genisson sotc mobile" src="https://github.com/user-attachments/assets/f5ccb999-289d-44d9-845a-18ecae26ee9c" />

## How it works

The recompiler translates the disc’s MIPS executable and the KERNEL, MANAGER,
and GAMECORE modules to C++. Desktop builds compile that code for x86_64 on
your computer. On Android, the APK with the preparation kit compiles the
SCUS-97472 code for ARM64 on the phone and caches the resulting runner.

The port reads models, textures, animations, and audio from your disc and runs
without PCSX2 or a BIOS. The runtime implements the PS2 services the game uses.
Manual decompilation continues upstream in Celosia.

**No ROM, BIOS, or generated game code is distributed.**

## Language support

**English and Brazilian Portuguese (Português) are available in the launcher
and in the port’s in-game settings menu.** The two settings are independent.

| Where | How to change the language |
| --- | --- |
| Launcher | New profiles open in English. Open **Settings → Launcher language** (**Configurações → Idioma do launcher**), choose **English**, **Português**, **Español**, or **日本語**, and select **Apply** (**Aplicar**). The launcher keeps your selection for future launches. |
| In-game settings | Choose **Settings → F1 settings language** in the launcher, or **System → Menu language** in the F1 menu. Choose **English**, **Português**, or **Automatic** to follow the system language. With a controller, press **Select/Back** twice quickly to open the F1 menu. |

After importing your disc, open **Settings → Campaign language** in the desktop launcher. The USA edition (SCUS-97472) offers English and **Português (Brasil)**. The Linux and Windows packages include the Brazilian Portuguese translation, and the launcher applies it offline when you select it and play. [Original translation release](https://www.retro-jogos.com/ps2-shadow-of-the-colossus/)

The PAL edition (SCES-53326) offers English, French, German, Italian, and Spanish, plus the original game menu. **Automatic** uses the launcher language when the edition supports it and falls back to English. Your choice is saved per edition. The original disc files stay intact, language changes reuse the compiled game, and the memory card is shared. Explicit non-English languages keep separate save states.

In RecompLauncher, **USA campaign language** controls English or Brazilian Portuguese
for the USA disc. **F1 settings language** controls only the port's settings menu.
The USA campaign choice is shared with the standalone launcher; changes apply on
the next launch. Use the standalone launcher's campaign selector for PAL languages.

## Campaign validation

**25% validated on Linux · 4 of 16 colossi.** Valus, Quadratus, Hydrus, and
Basaran are **100% validated** on the versions shown below. Two colossi have
been partially tested and ten are pending. The ending and credits are also
pending validation.

A colossus counts toward the total after testing the route, fight, HUD, weak
points, defeat effects, and save reload. Defeats recorded on imported memory
cards are outside the count. Results apply to the Linux versions listed.

| # | Colossus | Validation | Evidence or next test |
| --- | --- | --- | --- |
| 1 | Valus | **100% validated** | Fight, defeat, save, and reload verified. [Linux v0.2.7](https://github.com/GenissonEmilio/ShadowOfTheColossusPC/releases/tag/linux-v0.2.7) |
| 2 | Quadratus | **100% validated** | Route, climbing, HUD, both sigils, defeat, save, and reload verified. [Linux v0.9.5](https://github.com/GenissonEmilio/ShadowOfTheColossusPC/releases/tag/v0.9.5) · [Test record](docs/CAMPAIGN-VALIDATION.md#quadratus-na-v094-linux) |
| 3 | Gaius | Partial | The ascent, surface, and descent of the ramp were tested. The fight is pending. [Linux v0.3.1](https://github.com/GenissonEmilio/ShadowOfTheColossusPC/releases/tag/linux-v0.3.1) |
| 4 | Phaedra | Pending | — |
| 5 | Avion | Pending | — |
| 6 | Barba | Pending | — |
| 7 | Hydrus | **100% validated** | Rematch, sigil before damage, underwater camera, defeat, and reload on shore verified. [Linux v0.9.4](https://github.com/GenissonEmilio/ShadowOfTheColossusPC/releases/tag/v0.9.4) · [Test record](docs/CAMPAIGN-VALIDATION.md#hydrus-na-v093-linux) |
| 8 | Kuromori | Pending | — |
| 9 | Basaran | **100% validated** | Fight, sigil, defeat effects, save, and reload verified. [Linux v0.3.4](https://github.com/GenissonEmilio/ShadowOfTheColossusPC/releases/tag/linux-v0.3.4) |
| 10 | Dirge | Pending | — |
| 11 | Celosia | Pending | — |
| 12 | Pelagia | Pending | — |
| 13 | Phalanx | Pending | — |
| 14 | Cenobia | Pending | — |
| 15 | Argus | Pending | — |
| 16 | Malus | Partial | The route was tested past the second tunnel. The fight and ending are pending. |

[Validation criteria and test history](docs/CAMPAIGN-VALIDATION.md)

<img width="1282" height="774" alt="Shadow of the Colossus PC screenshot" src="https://github.com/user-attachments/assets/5dd81a7e-44d2-44fa-8f6b-86bf49129ac8" />

## Play

1. Download the package for your system from [Releases](https://github.com/GenissonEmilio/ShadowOfTheColossusPC/releases).
2. On Linux, make the `.AppImage` executable and open it, or extract the
   `.tar.gz` and open `ShadowOfTheColossusPC`. On Windows, extract the entire
   ZIP and open `ShadowOfTheColossusPC.exe`.
3. Choose your SCUS-97472 (USA) or SCES-53326 (PAL) disc image
   (`.iso`, `.7z`, `.zip`, or `.rar`).
4. Wait for the first build. On later launches, select **Play**.

Use **Compile / update** next to **Play** to prepare a build in the background
from an imported disc. The launcher shows **Build ready** when it finishes.
Select **Play** when you’re ready. **Compile / update** also checks the cache
and prepares a build for an updated runtime.

The compiler is bundled, so you can play without installing Docker or an SDK
or running commands. On desktop, Clang builds the generated game code and
the launcher chooses the number of parallel jobs based on CPU and available
memory. The launcher shows progress and verifies the cached executable before
reusing it. Updates limited to the launcher interface, shaders, or documentation
reuse the existing build.

### RecompLauncher

The packages include `recomplauncher.json` so RecompLauncher can set up the
port from a SCUS-97472 or SCES-53326 ISO. RecompLauncher runs preparation
in the background. Its settings cover aspect ratio, full screen, window size,
the graphics API, VSync, FSR 1, FPS display, volume, the F1 settings language,
and the USA campaign language.

By default, both launchers use the same data directory, memory cards, settings,
and recompilation cache. RecompLauncher explicitly selects its profile for
setup and play. At startup, the game uses the imported disc and verifies the
runtime cache.

To update through RecompLauncher’s library, open the **Updates** tab. The
catalog offers approved versions for each platform. To download approved
updates automatically, enable automatic updates in **Manage**. Initial setup
uses an `.iso` disc image.

The common requirements are an x64 CPU with SSE4.1, a GPU with OpenGL 3.3,
8 GB of RAM, and 15 GB of free storage. Linux requires **glibc 2.39 or later**
(Ubuntu 24.04+, Fedora 40+). The portable Windows package requires Windows 10
version 1903 or later, or Windows 11. A modern CPU and 16 GB of RAM are
recommended for recompilation.

On Linux and Windows, **Graphics API → Automatic** uses OpenGL. To try
experimental Vulkan with the USA edition (SCUS-97472), select **Vulkan** in the
standalone launcher’s **Graphics** tab or in RecompLauncher’s **Graphics API**
setting, then launch the game again. Vulkan requires the
native renderer and a compatible Vulkan loader and GPU driver. For direct
Vulkan output, turn off frame generation, FSR 1, FXAA, the 30 FPS presentation
limit, integer scaling, and custom GLSL shaders. PAL, incompatible
display settings, or a failed Vulkan startup use OpenGL. Check the active API
and the startup fallback reason in the `[graphics]` lines of `last-game.log`.

The game prefers the discrete GPU on hybrid systems. On Linux, the launcher
uses `switcheroo-control` to select the driver when it starts the game. On
systems without that service, fallback detection covers NVIDIA configurations
and laptops with both integrated and discrete Radeon graphics. Explicit driver
settings such as `DRI_PRIME=0` take priority. On Windows, the launcher requests
high performance for the compiled `game.exe` and respects an existing preference
in Windows graphics settings.

The active GPU appears in `last-game.log` under `Renderer:`. On desktop, the
FPS overlay shows new game images per second. With frame generation active, the
interpolated ones follow after a plus sign, as in **30 + 30 FPS**. The `[stats]`
lines record these rates as `realFps` and `generatedFps`, along with the display
lists the game sends to the renderer (`gameFps`) and window refreshes (`hostFps`). The `[display]` lines record frame copies, uploads and the longest
gap between new pictures. Toggle the counter with **Graphics → Show FPS** in the
launcher, **F1 → Display and sound → Show FPS** during play, or **FPS display** in RecompLauncher.
**FPS position**, below it in the F1 menu, moves the counter to another corner.

For a frame-rate report, stay in the same scene and record 20 seconds facing
each direction that makes the frame rate change. Keep the resolution, effects
and VSync fixed, and turn off frame generation while measuring. In the North
American edition, enable **Frame timing log** in the F1 debug options to record
time spent in the game, the renderer, GPU readback and render waits.

Open **About** to create a shortcut in your applications menu. The data location
is `~/.local/share/ShadowOfTheColossusPC` on Linux (under `XDG_DATA_HOME` if set)
and `%LOCALAPPDATA%\ShadowOfTheColossusPC` on Windows. Saves are memory card
images in `player/memcards`. Use the **Saves** tab to import or export an 8 MB
PS2/PCSX2 memory card (`.ps2`, 8,650,752 bytes) between computers. Close the
game before transferring it. Importing a card backs up the previous card in
`player/memcards/backups`. After importing, choose **Load Game** from the game’s
menu. **Open folder** uses the system’s default application and restores the
system library environment, including in the portable package. Your original
disc image stays intact.

## Launcher preferences and updates

Select the full-screen icon in the title bar or press **F11** to toggle launcher
full screen. The launcher remembers this preference. The tabs stay visible as
the page scrolls. Use **Settings → Interface sounds → Apply** to change whether
navigation and confirmation sounds play.

The launcher checks public GitHub releases on startup. When a compatible version
is available, **Update** takes the place of the installed version in the title
bar. Otherwise, select the version number to check again. The **Game** tab shows
the result of the check and the main changes of the installed version.

For the Linux tarball and Windows ZIP, **Update** downloads the package,
verifies the SHA-256 published by GitHub, updates the launcher in the same
location, and opens the new version. The
updater preserves standard and portable profiles. Updates built with the same
compiler kit reuse existing disc imports and compiled games. A changed game
runtime or compiler kit needs a new build the first time you play that edition.
If v0.4.2 reports HTTP 403 when checking GitHub, install v0.5.0 from the
[Releases page](https://github.com/GenissonEmilio/ShadowOfTheColossusPC/releases).
Since v0.5.0 the launcher uses the manifest published with the packages to check
for new versions.

### Portable mode

The Windows ZIP and Linux tarball use portable mode by default. Extract
them to a writable folder. The imported disc, compiled game, saves, settings, and
logs are stored in `data/` beside the executable. To move the installation to
another folder or drive on the same OS, close the launcher and game, then move
the whole folder, including `data/` and `portable.ini` if present.

When the standalone launcher opens with no portable profile yet, it copies
the existing standard profile's game data and compatible completed builds
into `data/`. Allow enough space for the copy. The earlier profile stays
available for rollback and for RecompLauncher. After updating from an older
launcher, close it and open the new executable normally to start the transfer.
**Settings → Portable mode** shows the active path and lets you switch profiles.
For memory-card transfers, use the **Saves** tab. RecompLauncher
continues to manage its own profile and cloud saves.

### Linux AppImage

Use `chmod +x ShadowOfTheColossusPC-*-linux-x86_64.AppImage` once, then open the
file. On systems without working FUSE, run it with `--appimage-extract-and-run`.
The AppImage has the same system requirements as the Linux tarball and uses
the standard XDG data directory by default. **Settings → Portable mode**
stores the profile next to the image as `<filename>.data/` with a
`<filename>.portable.ini` settings file. Move those two paths along with the
AppImage when using a portable profile.

The launcher checks for newer AppImages. Its download button opens the
GitHub download in your browser. Check the SHA-256 against the release's
`.AppImage.sha256` file, close the launcher and any running game, and replace
the old image at the same path. Keep that filename to retain portable data
and the installed desktop shortcut. Make the replacement executable.

## Save states

On Windows and Linux, press **F5** to quick save and **F8** to quick load. In **F1 → Save states**,
choose the quick slot or one of five manual slots to save, load, or delete a
state. The manager displays timestamps and file sizes and asks for confirmation
before overwriting or deleting a slot. Files are stored in `player/savestates`.
The launcher displays the shortcuts and opens the folder from the **Saves** tab.

Save states capture execution state, memory, audio, and native services. They
can carry across updates of the same disc edition when the state schema and
saved execution points are supported. Loading a legacy state preserves its
original file. The loader checks the state before touching the running game,
and writes are atomic. Save states support the launcher's default native mode
on Windows and Linux. If the game reports an unsupported save point, wait for
the video or loading operation to finish. Rendering caches are rebuilt on load.

Keep saving at shrines for persistent progress on the memory card. Loading a
state preserves the current memory card. If the card changed since the state
was captured, the game detects it as a new insertion before it can write to it.

## Full screen and shaders

<img width="1282" height="774" alt="Shadow of the Colossus PC graphics screenshot" src="https://github.com/user-attachments/assets/e07df3fd-04f2-4dbd-af32-0faa8ec42773" />

In **Graphics**, choose **Fullscreen · monitor resolution** for a borderless
window that covers the display. In the USA edition, **Adaptive widescreen**
expands the camera to fit displays from 4:3 through 32:9 and preserves the
proportions of the HUD and menus. Pre-rendered movies keep their original framing.
**Original 4:3**, **Stretch**, and **Pixels** remain available. Press **F11** to
toggle fullscreen and use **F1 → Display and sound** to change the aspect ratio during play.

Under **Graphics → Graphics profile**, choose **Original**, **Balanced**,
**Enhanced**, or **Ultra**. Profiles adjust internal resolution, FXAA, texture
filtering, and the level of model and water detail. Use **F1 → Graphics quality** to
change these options during play. [Graphics profile table](docs/SHADERS.md#perfis-gráficos)

Set the window size and **FSR 1** in **Graphics** or **F1 → Display and sound**. Use
**F1 → Graphics quality → Resolution** to set the internal render resolution. FSR 1
upscales the image from the internal resolution to the display area.

**F1 → Display and sound → VSync** synchronizes frame presentation with the monitor to reduce
tearing. VSync is enabled by default and can be changed during play.

**F1 → Display and sound → Frame generation** (**Disabled**, **2x**, **3x** or **4x**)
multiplies the frames shown by adding generated ones between those the game
draws: with 2x, 60 FPS become 120 and 50 become 100. With VSync the total stops
at the monitor's refresh rate, so a 60 Hz monitor has no room for more than 60.
The game simulation keeps its original rate; with **Limit to 30 FPS** on, 2x
shows 30 + 30. Frame generation is disabled by default and adds input delay.

**Import shader…** copies a **GLSL 330** post-processing fragment shader (`.frag`,
`.fs`, or `.glsl`) and compiles it with your graphics driver. The launcher keeps
the previous selection if validation fails. **Use HD sharpening** enables the
bundled filter. **Disable** restores the original image. Changing shaders takes
effect on the next launch and reuses the existing game build.

The bundled template uses `texture0`, `fragTexCoord`, `fragColor`, `colDiffuse`,
`sourceSize`, `outputSize` (physical pixels), and `time` (seconds). The port
applies filters to the final game image before drawing the menu and FPS
counter. Texture and geometry resolution come from the game and its render
settings. ReShade `.fx` and RetroArch `.slangp` presets lack direct compatibility.
[Shader format and examples](docs/SHADERS.md)

## Texture mods

Open **Textures → Select folder…** in the desktop launcher with the USA edition
(SCUS-97472). The native renderer supports packs on Linux and Windows with OpenGL
or Vulkan. PAL and the GS compatibility renderer use the original textures.
Changes take effect at the next launch. **Disable pack** keeps the stored pack
and restores the original textures.

On Android, the launcher can import a native-ID folder or a mapped USA pack.
Follow the [Android texture pack instructions](PS2Recomp/android/README.md#texture-packs).

- **Native packs** use PNG and DDS files named with the port’s 16-digit texture
  IDs. To create a pack, enable **Export textures during gameplay**, visit the
  relevant areas, and choose **Open export folder**. Keep the filename and aspect
  ratio when editing the image. Each session exports up to 512 MiB of PNGs.
- **PCSX2 packs** can use the usual `SCUS-97472/replacements` layout, including
  nested folders. If the pack author or another player supplies a verified
  `texture-map.json` for your pack, place it in the matching folder of the
  extracted pack and select that folder. You can enable the pack without dumping
  textures. Keep the same folder layout relative to the map.

  To create a map, disable texture replacements in PCSX2 and dump the original
  textures from the USA disc. Enable texture export in the port and visit the same
  areas in both builds. Select the extracted pack and, when asked, choose the
  PCSX2 `dumps` directory. The importer compares dimensions
  and exact RGBA pixels after converting GS alpha to the port’s export range. It
  counts mapped, unmatched, ambiguous and skipped textures. Visit more areas and
  select the pack again to expand coverage. Ambiguous matches, cropped regions
  without an exact full-image match and standalone mip files are skipped.
  After mapping, choose **Export map…** in **Textures** to save a
  `texture-map.json` for other players using the same pack. The map holds the
  successfully matched IDs and relative paths. The export dialog starts in the
  folder you originally selected. Keep the map in a separate location while
  collecting more captures since the launcher uses a sidecar map when available.
- **Other packs** can provide a `texture-map.json` in the selected folder with
  verified native IDs and paths relative to the pack. Each ID can name one PNG or
  DDS, or an array containing both. Keep PNG and DDS files from this format in
  standard image alpha range for version 1. Exported PCSX2 maps use version 2
  with `"alpha": "gs"` to preserve the pack's transparency.

```json
{
  "version": 1,
  "serial": "SCUS-97472",
  "textures": {
    "0400123456789abc": "Environment/Stone.dds"
  }
}
```

The launcher caches the imported mapping locally and keeps the images in their
original pack folder. Images must retain the aspect ratio and fit within 4096 px
per dimension and 64 MiB per file. DDS support covers 2D BC1 (DXT1), BC2 (DXT3),
BC3 (DXT5) and BC7 (DX10), including supplied mip levels. The renderer generates
missing mip levels when enabled. For the same ID it tries PNG first, then DDS,
and uses the original texture if neither replacement loads.

## Controls

In the game, **F1** or **Select + Start** opens the settings menu. **F3** or
**L3 + R3** asks before closing the game. Use the mouse, keyboard, or controller
to confirm or cancel.

In the launcher, use the D-pad or stick to move focus, **A/✕** to confirm, and
**B/○** to go back or close dialogs. **LB/RB** or **L1/R1** switch tabs.
**Start/Options** starts the prepared game, and **←/→** adjust the selected
control. In the file picker, **Y/△** opens the parent folder. Controllers
recognized by SDL2 use the bundled mappings and the profile saved through
**Configure my controller…**. The launcher shows shortcuts when a controller
is connected. Controller navigation works while the launcher window has focus.
The launcher releases the device while the game or calibration is open.

**Select/Back** or **F1** opens the launcher’s settings and returns to the game.
Page Up and Page Down switch tabs. Buttons grow when focused or
hovered, and their clickable areas stay the same size. **F11** toggles launcher
full screen. Arrow keys, Enter, and Esc also work with Steam Input profiles
that emulate the keyboard. The launcher detects newly connected controllers
and combines physical and virtual input to avoid duplicate confirmations.
**Settings → Controls** shows detected devices and flags unmapped controllers.

Under **Settings → In-game button icons**, choose **Automatic**, **PlayStation**,
**Xbox**, or **Keyboard and mouse**. For new profiles, **Automatic** is the
default. Icons follow the last device used during play. An idle controller or
minor stick drift leaves the current selection in place. Keyboard and mouse
icons follow the bindings in **Controls**. Existing profiles retain the manual
choice until you select **Automatic**. Controllers exposed by Steam Input as
Xbox devices use Xbox icons, and you can still choose a mode manually.

This setting changes the game elements that use the original North American disc’s
controller icon atlas. PAL and tutorial art with fixed button images keep their
original icons. Modified disc textures can also keep their original icons.
Mode changes take effect when you next start the game.

Under **Settings → Assists (cheats)**, **Infinite health** and **Infinite grip**
are independent options. Both are off by default and take effect on the next
launch. They prevent normal health or grip depletion. Wander’s maximum health
and grip and the game’s scripted events are retained. [Assist scope and tests](docs/ASSISTS.md)

**LAN multiplayer (experimental, USA edition)** lets two players on the same
local network fight the colossi together, across Linux, Windows and Android.
Choose **Multiplayer → Host Game** on the title menu of one game and
**LAN Lobby** or **Join Game** on the other. The host runs both Wanders and
sends its picture and sound to the guest, whose controller drives the second
Wander. [How to play and current limits](docs/MULTIPLAYER.md)

The **European PAL edition (SCES-53326)** has its own recompilation cache.
**PAL renderer → Automatic** uses native rendering on Linux and Windows. Select
either renderer manually in the launcher. Save progress on
the memory card.
[PAL support](docs/PAL-SUPPORT.md)

| Keyboard | PS2 control |
| --- | --- |
| WASD | Move |
| Space | Jump / mount · △ |
| Mouse | Move camera / aim while drawing the bow |
| Left / right / middle click | Attack · □ / grab · R1 / action · ○ |
| Q / E | Previous / next weapon |
| F / R | L1 / L2 |
| C / Left Shift | Call / spur Agro · ✕ / R2 |
| Esc / I | Start / Select |
| Enter / Backspace | Confirm / go back in menus |
| ↑ / ↓ | D-pad up / down |
| ← / → / Page Up / Page Down | Move camera with keyboard |
| Left Ctrl / V | L3 / R3 |
| F1 | Settings, release cursor, and **Quit game** |
| F3 | Confirm before closing the game |
| F5 / F8 | Quick save / quick load |
| F11 | Toggle windowed and full screen |

Under **Controls → Customize keyboard and mouse…**, rebind actions to a key
or mouse button. Adjust sensitivity, invert either axis, or disable mouse
camera controls. The profile is saved locally and applied the next time you
start the game. The preview highlights keys and mouse buttons while held.
F1, F3, F5, F8, F9 (diagnostics), and F11 are reserved. Delete
clears a binding in the editor. Opening the F1 menu or switching windows
releases the cursor. Release any controls held during the transition before
resuming play. Esc pauses the game.

USB and Bluetooth controllers are supported. The F1 menu includes video,
effects, sound, and language settings for the port’s interface. On Linux,
built-in mappings cover the Zikway HID gamepad / GameSir Nova Lite in HID mode
(USB `3537:1041`), including the D-pad, sticks, and triggers.

The runtime also bundles 743 Linux entries from the community
[SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB), with
GUIDs adapted for GLFW. The game and the F1 menu respond to the recognized
controller currently sending input, regardless of USB position. Reconnecting a
controller works without restarting the game. **Controls → Configure my controller…**
opens a live diagram for a recognized device. Xbox, PlayStation, and Nintendo
layouts highlight held buttons and show stick and trigger movement. Use
**Automatic mapping** to remove the selected device’s custom mapping and
restore its default when one is available. The setup tool follows the launcher
language (English, Portuguese or Spanish; Japanese currently falls back to English).
Manual remapping remains available for unknown devices or an explicit custom
layout: select the device, release the sticks, and follow the 20 steps.
The profile persists across launches and also works
in the F1 menu. Xbox/XInput, PlayStation, Nintendo, and generic controllers work when
Linux exposes them as joysticks. Mappings are independent of the device’s
marketing name or physical layout. Enter skips unavailable inputs, Backspace
repeats the previous step, and Esc cancels and keeps the existing profile.
Each device has its own profile. Developers can also specify mapping files
through `PS2X_GAMEPAD_MAPPINGS` or use `SDL_GAMECONTROLLERCONFIG`. Windows loads
the bundled controller database before custom overrides; an explicit database
can be provided with `PS2X_GAMEPAD_DATABASE`.

### Editing controls for a RecompLauncher installation

For a game installed through RecompLauncher, close the game, open its
installation folder, and run the packaged launcher with the command below.
This opens **Controls** on the same profile used by RecompLauncher’s Play
button. On Windows, use PowerShell from the game folder. On Linux, use a
terminal next to the unpacked launcher executable.

```powershell
.\ShadowOfTheColossusPC.exe --recomplauncher-controls
```

```sh
./ShadowOfTheColossusPC --recomplauncher-controls
```

Pass `--data-dir` with the same path as Play if your installation uses a custom
profile directory. Reopen the game from RecompLauncher to apply the mappings.

## Fidelity fixes under validation

The renderer captures additional HUD routines, including the attack charge
ring. The texture cache checks the entire animated palette to avoid reusing
stale colors or alpha values when an entry changes. Collisions use the translated
original code by default. Experimental rewrites are disabled so that the VU0
register state follows the original behavior.

Synthetic tests cover these fixes. The October 28 test record describes three
routes around the Cliff Path shrine using the supplied memory card and a fix
for stale graphics in the cache. See [campaign validation](#campaign-validation)
for fight status and the [October 28 test record](docs/FIDELITY-2026-10-28.md).

## Build and test

For development, install Docker and Python 3, then run the following commands.

```sh
python3 -m unittest discover -s tests/linux -v
tools/linux/build.sh
```

To build the AppImage from the Linux package, install `squashfs-tools` and run
`python3 tools/desktop/release/appimage.py`. This reuses the launcher and
compiler kit already packaged under `dist/ShadowOfTheColossusPC`.

This build runs **without a ROM** and produces the launcher, runtime libraries,
and compilation kit. The packaging checks exclude disc images, PS2 executables,
XFF modules, generated game code, and saves. The Linux workflow runs these tests
and builds on every push and pull request. Gameplay is validated locally with a
user-supplied disc. CI runs without game files.

The desktop workflows compare the compiler inputs against the latest stable
release by default. When compatible, they verify and reuse its platform kit
and build ID. Runtime or compilation-pipeline changes use the full builds.
Use the successful `main` run IDs when staging the release assets.

Both desktop packagers include the authorized v1.0 Xdelta at
`tools/desktop/assets/campaign/pt-BR.xdelta` as a launcher resource. The launcher
checks its SHA-256 before applying it to the imported USA disc.

CI also tests OpenGL presentation on virtual 16:9 and ultrawide monitors. It
checks native resolution, side bars, stretching, filtered pixels, rejection of
invalid GLSL, disabling the filter, and restoration of the previous window size.

The original development pipeline is available in `./celosia`, with its stages
covered in the [upstream documentation](docs/UPSTREAM-CELOSIA.md). Select a
release package to use the graphical launcher.

## Credits and licenses

- The main upstream revision is **HenryKun55/celosia e0bc43d6d4eb8cc1a022c4b277f396be3ee4fbbe**,
  with selected native routines and optimizations from **c2514d9**. Manual game
  decompilation and native coverage of PS2 services and rendering are tracked
  independently. [Celosia integration notes](docs/CELOSIA-INTEGRATION-2026-11-17.md)
- Celosia and PS2Recomp are under **GPL-3.0**. Corresponding source for the port
  ships in `compiler/source`. [LICENSE](LICENSE)
- The Linux launcher and original vector illustration are by GenissonEmilio
  under the MIT license. The flow was adapted from the ForbiddenMemoriesPC
  and CrashBandicootPC launchers. [Launcher license](tools/desktop/LICENSE)
- The Brazilian Portuguese text and graphics patch v1.0 is by **Gledson999**
  (translation and ROM hacking) and **Mumm-Ra / STR Brasil** (tools).
  This project includes the original patch with permission. [Original release on Retro-Jogos](https://www.retro-jogos.com/ps2-shadow-of-the-colossus/)
- [Tenkaichi3Decomp](https://github.com/stufno102/Tenkaichi3Decomp) was a reference
  for PS2 disc import and compilation. Its game code is specific to Dragon Ball.
- Compiler libraries keep their licenses and version information in
  `compiler/licenses` and `compiler/packages.txt` inside the release package.

Shadow of the Colossus belongs to Sony / Team Ico. This is an unofficial project.
Full upstream credits are available in the Celosia documentation.

[![Verified developer on RecompStore](https://recompstore.com/assets/press/verified-dark.svg)](https://recompstore.com/dev/genissonemilio)
[![Get it on RecompLauncher](https://recomplauncher.com/assets/press/launcher/badge-dark.svg)](https://recomplauncher.com/game/shadowofthecolossuspc)

[![Architecture diagram of genissonemilio/shadowofthecolossuspc](https://gitdiagram.com/genissonemilio/shadowofthecolossuspc/diagram.png)](https://gitdiagram.com/genissonemilio/shadowofthecolossuspc?utm_source=readme&utm_medium=picture)

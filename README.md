# Daytona 3 Loader

Version 0.1

> **Early release.** Daytona 3 Loader is a young project. Settings and file locations may still change between
> versions. Feedback and bug reports are welcome.

Play the arcade game Daytona Championship USA (also known as Daytona USA 3, 2017) on Linux and Windows, at the correct
speed, in the native resolution of your display and with a controller. No arcade hardware and no other arcade loader
is needed.

It consists of

- a loader (`dinput8.dll`) that the game loads itself. It replaces the cabinet's controls and wheel motor, sets the
  resolution and keeps the game at its original speed at any frame rate,
- an input program (`d3input`) for controllers, wheels, vibration and force feedback,
- a launcher window for setup, settings and controls, which can be used with a controller. Everything is also
  available on the command line.

You need your own copy of the game. No game files are included, and the game folder is never modified.

![Launcher, Drive page](docs/screenshots/drive.png)

![Pause menu in a race](docs/screenshots/menu-paused.jpg)

[Download](../../releases/latest)

## Support

If you want to support the project, you can buy me a döner:

<p align="center">
  <a href="https://www.buymeacoffee.com/vornoff"><img src="https://img.buymeacoffee.com/button-api/?text=Buy%20me%20a%20d%C3%B6ner&amp;emoji=%F0%9F%A5%99&amp;slug=vornoff&amp;button_colour=941F29&amp;font_colour=FFF3D6&amp;font_family=Cookie&amp;outline_colour=000000&amp;coffee_colour=ffffff" alt="Buy me a döner" /></a>
</p>

## Supported version

Only `Daytona.exe` with SHA-256 `9464f87f650bb17cf551ce5e956a5fe5605881d7d5f55d6d14abcfc5c1d81ae4` is supported. The
launcher refuses other versions before anything is patched.

## Features

- **Correct speed.** The game computes one step per picture and therefore runs too fast on fast displays. The loader
  keeps it at its original 60 steps per second, whatever the frame rate.
- **More than 60 fps.** At higher frame rates, additional pictures are drawn between two steps of the game, so motion
  becomes smoother without changing the speed. Any rate works, not only multiples of 60.
- **VRR.** On FreeSync and G-SYNC displays the frame rate stays just below the refresh rate.
- **Any resolution.** 1080p, 1440p, 4K or whatever your display uses, rendered natively. On 16:10 and ultrawide
  displays the 3D view fills the screen; menus and the race display stay undistorted in a centred 16:9 area.
- **HDR.** Optional HDR10 output: sun, sky, paint and sparks use the brightness range of an HDR display instead of being
  cut off at white. Colours, menus and race display stay as they are.
- **Controllers.** DualSense, Xbox and every other controller SDL knows, plus wheels, joysticks and the keyboard.
  Everything can be remapped, including the four gears of an H shifter.
- **Vibration and force feedback.** The signals for the cabinet's wheel motor become vibration on controllers and
  steering force on wheels, both adjustable.
- **Pause menu.** Pauses the game at any point, with sound, vibration and the race clock standing still. All options for
  display, sound, controls and mapping can be changed there while the game is running.
- **Championship progress.** Saved after every race you qualify in, so a championship can be continued later, even after
  a lost race or a restart of the game.
- **Saves.** High scores and cabinet settings are kept apart from the game folder and backed up before a start
  whenever they have changed.
- **Cabinet test menu**, started from the launcher.

## Known issues

- The Windows version has only been tested with Wine so far, not on a real Windows PC.
  With Wine it adds an entry for `Daytona.exe` to the DLL overrides of the prefix, because the game does not start with
  Wine's own shader compiler.
- Force feedback has only been tested with simulated wheels, not with real ones. If the wheel pulls away from the
  centre, turn on *Controls → Invert force feedback*.
- Pictures between two steps of the game add up to one step (1/60 s) of display latency. For the lowest latency, set
  *Display & Sound → Frame rate* to 60.
- Linked cabinets (multiplayer) are not supported.
- While the game runs, it opens a web page of its developers on port 23232, see
  [The game's own web interface](#the-games-own-web-interface).

## The game's own web interface

While the game is running, `http://127.0.0.1:23232/` shows a page titled "NRT Web Interface". **This is not a feature of
the loader.** It is a developer tool that is part of the game itself, and the loader neither adds, uses nor changes it.
The page has windows for scene, lights, textures, resources and shaders. It is not needed for playing, and it is gone
as soon as the game ends.

The game opens the port on all network interfaces, not only for your own PC. Unless a firewall blocks it, other devices
in your network can open the page too, and it does not ask for a password. If you do not want that, block incoming
connections to TCP port 23232 in your firewall; the game does not need them.

## Installation

Download the latest version from the [releases](../../releases).

### Linux

A 64-bit x86 desktop Linux with glibc 2.39 or newer (2024 and later, for example Fedora 40, Ubuntu 24.04, Debian 13 or
current Arch) and a graphics driver with Vulkan support, as desktop distributions install it.

1. Make the AppImage executable: `chmod +x Daytona3-Loader-<version>-x86_64.AppImage`
2. Start it.

Nothing else has to be installed. The game is a Windows program; the Wine it needs is part of the AppImage (from
[GE-Proton](https://github.com/GloriousEggroll/proton-ge-custom)), as is everything the launcher uses. Wine, Proton,
Steam, Lutris, 32-bit libraries and an internet connection are not needed. A GE-Proton of your own (11 or newer, in
Steam or Lutris) can be chosen under *System → GE-Proton*.

To keep settings and saves next to the AppImage, for example on a USB drive with a Linux file system, create a folder
with the name of the AppImage plus `.home`:

```sh
mkdir Daytona3-Loader-<version>-x86_64.AppImage.home
```

### Windows

Windows 10 or 11, 64-bit, with a Direct3D 11 graphics card.

1. Unpack the whole `Daytona3-Loader-<version>-windows.zip` to a folder of your choice.
2. Start `Daytona 3 Loader.exe`. If SmartScreen warns about an unknown publisher, choose *More info → Run anyway*.

### First start

1. Choose the game folder, the one that contains `Daytona`, `assets` and `GameData`. A folder above it works as well.
2. Press *Start*. On Linux the first start takes a little longer because Wine is set up.

## Playing

The launcher has five pages:

- **Drive**: start the game; the gauge shows your pedals and steering live.
- **Display & Sound**: resolution, frame rate, VRR, VSync, fullscreen, HDR, volume and, on Linux, gamescope.
- **Controls**: strength of vibration and force feedback, dead zone, steering curve and range.
- **Mapping**: select a function, then press a button or move an axis or pedal.
- **System**: game folder, GE-Proton (Linux), cabinet test menu, camera, saves, log and diagnostics.

![Launcher, Display & Sound page](docs/screenshots/display.png)

![Launcher, Controls page](docs/screenshots/controls.png)

### Default controls

| Function | Controller | Keyboard |
|---|---|---|
| Steer | left stick | Left / Right |
| Accelerate, select in menus | R2 or A (cross) | Up |
| Brake | L2 or X (square) | Down |
| Start | Start (Options) | Enter |
| View 1 to 4 | d-pad up, down, left, right | 1 to 4 |
| Shift up / down | R1 / L1 | A / Z |
| Pause menu | Share / Create / View | Esc |
| Quit at once | not set | not set |

In the game's menus you choose by steering and confirm with the accelerator. The keyboard works while the game window
has the focus.

### Pause menu

Esc or the Share button opens the pause menu: *Continue*, *Options* and *Quit game*. Choose with the d-pad,
the left stick or the arrow keys, confirm with A (cross) or Enter, go back with B (circle) or Esc. With a wheel,
steer to choose, confirm with the accelerator and go back with the brake; assign a button to *Mapping → Pause menu*
first.

*Options* has the same settings as the launcher, except for the game folder. Left and right change a value, L1 and R1
(Page Up and Page Down) change the page. Everything takes effect at once, only resolution, HDR on/off, gamescope and camera need
a restart; *Restart the game now* appears when one of them was changed. The launcher keeps the changes. To map a function,
select it and press the new button or key, or move the axis or pedal; Delete clears it.

![Pause menu, Display & Sound options](docs/screenshots/menu-display.jpg)

![Pause menu, Controls options](docs/screenshots/menu-controls.jpg)

![Pause menu, System options](docs/screenshots/menu-system.jpg)

Wheels use their first axis for steering and common pedal axes by default. If the pedals do not fit, assign them on
the *Mapping* page.

### Championship

A championship has three races, and the first three places qualify for the next one. As soon as you have qualified, the
loader saves places and times. When you choose *Championship* again, it asks whether to continue with the next race or to
start over. You choose car and transmission again.

The progress stays when you lose a race or quit, so you can repeat the race. It is deleted when you reach the goal of the
third race or choose *Start over*.

### Frame rate and VRR

| Display | Recommended |
|---|---|
| VRR (FreeSync, G-SYNC) | *Frame rate: Like the screen*, *VRR: On*, *VSync: Off* (default) |
| without VRR | *Frame rate: Like the screen*, *VRR: Off*, *VSync: On* |
| slow graphics card | *Frame rate: 60* or a lower resolution |

If VRR does not work on your Linux desktop, try *Display & Sound → gamescope*.

### HDR

1. Turn on HDR for the display in the settings of Windows or of your Linux desktop.
2. Turn on *Display & Sound → HDR* and start the game.
3. Set *HDR: brightness* so that menus look as bright as you like them. *HDR: peak brightness* limits the highlights;
   *Like the screen* uses what the display reports. Both can be changed in the pause menu while the game shows the result.

On Linux, HDR needs a Wayland desktop that supports it. The game then runs directly on Wayland instead of XWayland. If
HDR is on, turn *gamescope* off: inside a desktop it often does not pass HDR on. If the display is not in HDR mode, the
game shows its normal picture.

### Cabinet test menu

*System → Cabinet test menu* opens the operator menu with bookkeeping, input and output tests and game settings. View 1
and View 2 (d-pad up / down) move the arrow, Start selects.

### Driver photo camera

The cabinet takes photos of the drivers. This is turned off by default, so the game does not use your webcam. Turn it
on under *System → Driver photo camera*.

## Command line

On Linux use `./Daytona3-Loader-<version>-x86_64.AppImage cli`, on Windows `"Daytona 3 Loader.exe"`, followed by:

```sh
game "/path/to/game"        # choose the game folder
start                       # start the game with the saved settings
start --test                # cabinet test menu
set resolution 2560x1440    # auto = resolution of the display
set fps 120                 # auto = like the display
set vrr on                  # also vsync, fullscreen, hdr, gamescope, camera
set hdr_white 200           # HDR: brightness of the normal picture in nits, hdr_peak = auto or nits
set rumble 80               # vibration in percent, force = force feedback
status                      # what was found, connected devices
runner                      # download GE-Proton (only when running from source)
```

## Files

| | Linux | Windows |
|---|---|---|
| Settings | `~/.config/daytona3-loader` | `%APPDATA%\Daytona3Loader` |
| Saves, backups, log | `~/.local/share/daytona3-loader` | `%LOCALAPPDATA%\Daytona3Loader` |

The game runs from the `runtime` folder in there. It links to your game files and is rebuilt on every start. The
newest 10 backups of the saves are kept.

To update, replace the AppImage or the unpacked Windows folder. Settings and saves stay in place.

## Troubleshooting

| Problem | Try |
|---|---|
| *This version of Daytona.exe is not supported* | the EXE is a different or modified version, see [Supported version](#supported-version) |
| AppImage does not start, message about `fusermount` | install `fuse3` or start it with `--appimage-extract-and-run`; FUSE 2 is not needed |
| Game ends right after the start | *System → Open log*; on Linux check that Vulkan works (`vulkaninfo`) |
| Controller is not detected | check whether `status` on the command line lists it |
| HDR is on but the picture looks normal | check that HDR is on in the system settings and *gamescope* is off, then restart the game; the log says `hdr: on` when it works |
| Tearing | turn on VRR, or VSync on displays without VRR |

### Reporting a problem

Please open an issue and include

- your system, graphics card and the loader version,
- your display resolution and refresh rate,
- the name of the controller or wheel,
- `last-run.log` (*System → Open log*), recorded with *System → Diagnostics* turned on. It can contain your user name
  as part of folder names.

## Building from source

The packages are built with Podman or Docker, so no compiler is needed on your system:

```sh
podman build -t daytona3-build:3 -f packaging/Containerfile packaging
APPIMAGETOOL=/path/to/appimagetool packaging/build-appimage.sh
packaging/build-windows.sh
```

| Path | Content |
|---|---|
| `loader/` | loader DLL (C) |
| `input/` | input program (C, SDL 2) |
| `launcher/` | launcher window and command line (Python, Qt Quick) |
| `packaging/` | AppImage and Windows package |
| `docs/` | screenshots |

`build/d3input selftest` checks the input program with virtual devices.

## License

The loader's own code is released under the MIT License, see `LICENSE`. Third-party components keep their own licences;
the packages contain Qt for Python (LGPL-3.0), Python (PSF), SDL 2 (zlib) and Barlow Condensed (OFL-1.1). See
[third-party.md](packaging/third-party.md).

Daytona USA and Sega are trademarks of their respective owners. This project is not affiliated with or endorsed by them.

<br>

<p align="center">
  <a href="https://www.buymeacoffee.com/vornoff"><img src="https://img.buymeacoffee.com/button-api/?text=Buy%20me%20a%20d%C3%B6ner&amp;emoji=%F0%9F%A5%99&amp;slug=vornoff&amp;button_colour=941F29&amp;font_colour=FFF3D6&amp;font_family=Cookie&amp;outline_colour=000000&amp;coffee_colour=ffffff" alt="Buy me a döner" /></a>
</p>

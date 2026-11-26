# Bejeweled 3 Capture Fix

Stops Bejeweled 3 from locking up Windows when Discord or OBS captures it, by running the game as a borderless window instead of exclusive fullscreen.

- **The Problem:** With the game open, window capture from Discord, OBS or similar software made mouse clicks outside the game stop registering, which would hang the system until a hard reboot. This bug only seems to happen whilst capturing the game directly.

- **The Solution:** The game normally asks Windows for *exclusive fullscreen*. This swaps that request for a **borderless window** the same size as the game. It looks the same, and capture tools get an ordinary window to capture.

- Alt+Enter still switches to the game's own windowed mode and back.

- It also keeps a log (`b3fix.log`) that is written straight to disk, so if something ever does lock up, the last few seconds should survive a reboot.

- As with everything I do, there's no network access in my code, and nothing runs outside the game.

> Tested on the **Steam version of Bejeweled 3 on Windows 11**, streaming to Discord (with a modified `Bejeweled3.exe`; the original exe also runs fine with it). See [Compatibility](#compatibility) for what has and has not yet been tested.

## Quick Start

1. Download the zip from the Releases page of this repo and extract it anywhere you like.
2. Close Bejeweled 3, then double click **`install.cmd`**. It finds the Steam copy by itself, and asks for the game folder if it can't.
3. Start the game from Steam as usual. It now opens as a borderless window.
4. Capture it with Discord or OBS like any other window.

If you'd rather install it yourself, take the two .DLL files and b3fix.ini, and paste them next to your Bejeweled3.exe, inside your game install folder.

To undo it, double click **`uninstall.cmd`**, or delete said DLL files.

## How it works

In exclusive fullscreen, Windows backs the game with a hidden, always-on-top helper window (`D3DProxyWindow`) laid over the real one, and that seems to be the path capture software chokes on. I never caught the freeze in a debugger, so that is my best explanation rather than a proven one, but taking that path away made the freeze go away on Discord specifically.

The game loads Windows' `d3d9.dll` and `ddraw.dll` by name, looking in its own folder first. [`src/b3fix.cpp`](src/b3fix.cpp) builds two stand-ins with those names (one source, built twice). Each loads the real Windows DLL by its full path and forwards everything to it, changing only a few calls: when the game asks for a fullscreen device (`CreateDevice` / `Reset`), the request is rewritten to a windowed one, and the game window becomes a borderless, non-topmost window the size of the picture, centred on its monitor. The DirectDraw half turns down any exclusive-mode or display-mode switch; the game only uses DirectDraw for off-screen surfaces, so that part is a safety net. The game rebuilds its window and graphics device every time you press Alt+Enter, so the swap is redone each time.

## How it interacts with your system

Everything it does is listed here, and the source is open so you can check.

- **Files it adds:** to the game folder, only: `d3d9.dll`, `ddraw.dll`, `b3fix.ini` (settings) and `b3fix.log`. Nothing is written anywhere else, and no game file is touched.
- **What it hooks:** a handful of function-table entries on the Direct3D 9 and DirectDraw objects the game itself creates, inside the game's own process. No global hooks, no other processes, no drivers, no services, and the game's `.exe` is never patched.
- **Windows it touches:** the game's main window only: its style border, size, position and always-on-top flag.
- **Threads:** one small thread wakes twice a second to write the log, and one more every two seconds for the frame stats. This will make no difference on your CPU usage.
- **The log:** `b3fix.log` has the game's path, its window and frame-rate information, and the *program name* (like `Discord.exe`) of whatever window is in front, so you can see what had focus when something went wrong. It never records window titles or keystrokes. Still, have a look before posting it anywhere. Past 1 MB the old log is kept as `b3fix.old.log` and a fresh one starts.
- **Network:** None. This project does not interact with your network or access the internet.
- **Registry, services, scheduled tasks, startup entries:** None. The only thing `install.cmd` reads is Steam's install path from the registry, and Steam's library list, to find the game. This is read only.
- **Uninstall:** `uninstall.cmd` removes the two DLLs, and only if they're ours; it won't touch someone else's `d3d9.dll`. `b3fix.ini` and `b3fix.log` can be deleted by hand.
- **Antivirus:** a `d3d9.dll` in a game folder is the same trick ReShade, DXVK and dgVoodoo use, and some antivirus products are wary of any DLL like that. The source is all here, so you can build it yourself if you'd rather not trust the zip :p

## Options

Settings live in `b3fix.ini` next to the DLLs and are read when the game starts, so restart the game after a change.

| Option | Meaning |
|---|---|
| `ForceWindowed` | **Default `1`.** The capture fix: borderless window instead of exclusive fullscreen. `0` leaves the game's fullscreen alone (logging only) |
| `Log` | Default `1`. Write `b3fix.log` |
| `LogWindowMessages` | Default `1`. Also log focus / size / activate messages sent to the game window |
| `Watchdog` | Default `1`. Log frame stats every 2 seconds, the foreground window and cursor every 5, and flag any time the whole machine stalls |

If it ever does lock up: reboot, then open `b3fix.log`. A `STALL:` line marks the moment, and the lines just before it show what the game was doing.

## Building from source

The game is 32-bit, so this needs the **x86 C++ tools** from Visual Studio or the Build Tools (the "Desktop development with C++" workload).

```powershell
.\build.ps1          # -> dist\d3d9.dll + dist\ddraw.dll
.\build.ps1 -Zip     # same, then bundles release\Bejeweled3Fix-<version>.zip
```

`install.cmd` installs straight from `dist\` after a build. The version number lives in one place, [`src/version.h`](src/version.h).

## Compatibility

Developed and tested on **Windows 11, NVIDIA RTX 4070, two monitors**, with the **Steam version of Bejeweled 3** (the 32-bit, patched, `Bejeweled3.exe`), with the freeze confirmed gone when streaming to **Discord**.

That Discord test used the **modified `Bejeweled3.exe`** that fixes 3D acceleration issues. I also ran the **original exe** with the fix, without capturing: it started, converted to a borderless window, held 60 fps, and handled Alt+Enter both ways exactly like the modified one. The patched exe skips the 3D-acceleration test's "not enough video memory" and "unsupported video card" failures, and also skips a file-signature check. This capture fix never touches the `.exe`. 

I have not checked OBS (it should behave the same now the game is an ordinary window), Windows 10, AMD or Intel graphics, other Bejeweled or PopCap games, non-Steam copies, or mixed-DPI multi-monitor setups. The window keeps whatever size the game asked for. If anybody would like to try it somewhere else and tell me how it went, I will take a look.

You can get the patched copy of the executable for modern systems [`here:`](https://www.pcgamingwiki.com/wiki/Bejeweled_3#3D_Acceleration_Not_Supported_error_on_modern_versions_of_Windows)

## Notes

I, and this project, have no affiliation with PopCap Games, Electronic Arts, or Valve. This is a separate, homemade fix for a problem on my own machine.

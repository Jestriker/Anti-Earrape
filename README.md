# Anti-Earrape

A tiny Windows tray app that catches sudden ear-splitting noise and turns down the app that made it. In voice chat that takes about a hundredth of a second. When the noise stops, the volume goes back to exactly where you had it.

It works with Discord, TeamSpeak, games, browsers, music players and anything else that shows up in the Windows volume mixer.

![The panel while guarding an app, and while turning down a blast](docs/panel.png)

> **License:** free for personal use. Selling it, sharing copies, using it at work or using any part of it in another app or product needs [written permission](https://github.com/Jestriker/Anti-Earrape/issues) first. The code is public, but this is *source-available*, not open source. See [LICENSE](LICENSE).

## What it does

1. It learns how loud each app normally is, and watches the sound going to your headphones.
2. When an app suddenly gets far louder than that, its volume drops to 5 %.
3. If it is still blasting after a quarter of a second, it is silenced completely. Repeat offenders are silenced sooner.
4. Once the noise has stopped, the volume fades back up in about a tenth of a second. If someone keeps doing it, the app stays down a little longer each time.

If you move the app's slider yourself while it is turned down, your setting wins.

## Your volumes always come back

Windows remembers the volume of every app, so a crash at the wrong moment could leave Discord at 5 % for good. To prevent that:

- Your volumes are written to disk *before* anything is ever turned down.
- A second, sleeping copy of the program watches the first. If it is killed or crashes, the volumes are back about 20 milliseconds later. If the sleeping copy itself is ended, a new one is started.
- After a power cut or a Windows crash, or if both copies are ended at the same moment, volumes are restored when Anti-Earrape next starts. An app that is not running yet is fixed as soon as it plays sound.
- Every volume it sets is a hair off a round percentage. That is how it recognises its own work later and never overrides a low volume you picked yourself.
- If your disk refuses to save, the tray icon and the panel say so.
- "Restore all volumes now" is in the panel and in the tray menu.

## Install

Download `Anti-Earrape.exe` from [Releases](https://github.com/Jestriker/Anti-Earrape/releases) once one is published, or [build it](#build-it-yourself). Put the file in a folder where it can stay, and run it. There is no installer and it does not need administrator rights.

It starts with Windows by default. The switch is on the panel, which opens when you click the tray icon.

Windows may show a SmartScreen warning because the file is not code-signed.

To remove it, switch off "Start with Windows", choose Exit from the tray menu, then delete the file and the folder `%LOCALAPPDATA%\Anti-Earrape`.

## Settings

**Sensitivity** applies to all apps. Try Relaxed if it reacts to things you wanted to hear, and Strict if too much gets through.

**The menu next to each app** picks how it is judged. It is chosen from the program's name, and you can change it:

| Mode | Made for | Reacts to |
|---|---|---|
| Voice | Discord, TeamSpeak, other voice chat | anything clearly louder than normal talking |
| Game | Games and unknown apps | only extreme noise, so gunfire and explosions stay |
| Media | Browsers, music and video players | only extreme noise |
| Leave alone | Apps you never want touched | nothing |

The small line on each level bar marks where that app gets stopped. It moves as the app's normal loudness changes, so a loud talker or a music bot is accepted after a moment.

Clip recorders such as Medal replay other apps' sound silently. They are recognised and left alone.

To change how far an app is lowered, exit the program and edit `duck` in `%LOCALAPPDATA%\Anti-Earrape\settings.ini`. It is a percentage from 1 to 50.

You can also pause protection for 10 minutes or an hour from the tray menu.

## How fast and how light

Measured on Windows 11 with an i9-14900KF, playing blasts at random moments through a real output device:

| | |
|---|---|
| Blast that reaches your ears, Voice mode | 9.3 ms typical, 12.1 ms at worst |
| The same in Game and Media mode | 22 ms typical, 30 ms at worst |
| Volume back after a one-off blast | about 0.45 s after it stops |
| CPU while an app plays | about 0.4 % of one core |
| CPU while nothing plays | none measurable |
| Memory | about 5 MB, plus 1.4 MB for the guard |

Game and Media mode wait for a second or third 10 ms step, because a gunshot or a drum hit is over by then and a blast is not. These figures are for full-scale noise. A less extreme sound takes longer to be sure about.

`tests/e2e.cpp` repeats the speed and CPU measurements on your own machine, at a level you cannot hear.

## What it cannot do

- **The first few milliseconds get through.** Windows mixes sound in 10 ms steps, and a new volume applies from the next step. You hear a short click where the blast would have been. Only an audio driver could do better.
- **It turns down the whole app.** Windows gets one mixed stream from Discord, so everyone in the call is quiet for that moment, not only the person screaming.
- **It cannot reach apps that bypass the Windows mixer**, such as audio software using ASIO or exclusive mode.
- **It can be wrong.** Very loud, heavily distorted talking or music can set it off for a moment, and a sharp full-volume ping can too. A few apps do not let Windows share their sound. In those, very loud music can stay down for longer.
- **Screen readers cannot read the panel.** The tray menu has all the same controls and works with them.
- **It is not certified hearing protection.** Keep your overall volume sensible.

It needs 64-bit Windows 10 version 2004 or newer. So far it has been tested on Windows 11 only.

## Privacy

No sound is recorded, saved or sent. It is measured in memory and thrown away. The only things written to disk are your settings and a short list of apps that played sound with their volumes, both in `%LOCALAPPDATA%\Anti-Earrape`. The app has no network code, does not inject anything into other programs and does not open their processes. It uses the same Windows interface as the volume mixer.

## Build it yourself

You need Visual Studio 2022 or its Build Tools with "Desktop development with C++", which includes CMake. There are no other dependencies.

```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release
```

The program is then at `build\Release\Anti-Earrape.exe`.

To run the tests against your real audio device:

```powershell
cmake --build build --config Release --target e2e
build\Release\e2e.exe
```

[docs/DESIGN.md](docs/DESIGN.md) explains how detection works and why it is built this way.

## Ideas for later

- A hotkey that silences everything at once
- A "test it" button that plays a harmless example
- A signed installer
- An overall limit per output device
- An optional driver that delays sound slightly, so not even the first click gets through

Found a false alarm or something it missed? [Open an issue](https://github.com/Jestriker/Anti-Earrape/issues) with the app's name, its mode and your sensitivity setting.

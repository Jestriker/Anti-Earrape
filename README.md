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

## It learns

Calls are not equally loud, so there is no fixed limit that works for everyone. Anti-Earrape remembers how loud each voice app usually is and keeps that between restarts. In the first minute it only knows roughly what to expect. The longer it has listened, the better it can tell a blast from someone shouting or laughing, also in a quiet call where a blast is far from the loudest sound your PC can make. A blast itself is not learned as normal, unless it goes on without a break for minutes. Then it counts as music.

Discord plays its pings and join sounds from a separate process, usually at another loudness than the call. Each process is learned on its own, so a ping is not judged by how quiet the call is.

You can correct it. The panel and the tray menu have two buttons for that:

- **Missed an earrape**: something loud got through in the last minute. That app is stopped sooner from now on.
- **That was no earrape**: it turned something down that you wanted to hear. That app gets more room.

It also takes a hint: if you turn a voice app down yourself right after something loud, or turn it back up while it is being held down, it moves a little in that direction.

"Forget what it learned" in the tray menu starts over.

## Your volumes always come back

Windows remembers the volume of every app, so a crash at the wrong moment could leave Discord at 5 % for good. To prevent that:

- Your volumes are written to disk *before* anything is ever turned down.
- A second, sleeping copy of the program watches the first. If it is killed or crashes, the volumes are back about 20 milliseconds later. If the sleeping copy itself is ended, a new one is started.
- After a power cut or a Windows crash, or if both copies are ended at the same moment, volumes are restored when Anti-Earrape next starts. An app that is not running yet is fixed as soon as it plays sound.
- Every volume it sets is a hair off a round percentage. That is how it recognises its own work later and never overrides a low volume you picked yourself.
- If your disk refuses to save, the tray icon and the panel say so.
- "Restore all volumes now" is in the panel and in the tray menu.

## Install

Download `Anti-Earrape.exe` from [Releases](https://github.com/Jestriker/Anti-Earrape/releases/latest), or [build it](#build-it-yourself). Put the file in a folder where it can stay, and run it. There is no installer and it does not need administrator rights. It adds itself to the Start menu, so you can find it again by typing "Anti-Earrape" in Windows search. If you delete that entry, it stays deleted.

The first start asks three things: which output you listen on, which apps you use, and how it should run. You can guard everything, or pick your headphones and a few apps so that it only looks after those. Anything you did not pick is left alone. "Set up" on the panel opens the questions again.

Only one copy runs at a time. If you start it again, or start a newer version, the new one closes the old one and takes over. Task Manager still lists the program twice: the second entry is the sleeping copy described above.

It starts with Windows by default. The switch is on the panel, which opens when you click the tray icon.

Windows may show a SmartScreen warning because the file is not code-signed.

### Updates

It asks GitHub once a day whether there is a newer version. If there is, it downloads it, compares it with the checksum published next to it, and installs it once no app is playing sound, so a call is never interrupted. If a new version crashes in its first minute or does not start, the old one is put back.

It never goes online before you have answered the questions of the first start. To decide about updates yourself, switch off "Update by itself" there or in the tray menu. "Check for a new version" is there too.

### Remove it

Switch off "Start with Windows", choose Exit from the tray menu, then delete the file, its entry in the Start menu and the folder `%LOCALAPPDATA%\Anti-Earrape`.

## Settings

**Sensitivity** applies to all apps. Try Relaxed if it reacts to things you wanted to hear, and Strict if too much gets through.

**The menu next to each app** picks how it is judged. It is chosen from the program's name, and you can change it:

| Mode | Made for | Reacts to |
|---|---|---|
| Voice | Discord, TeamSpeak, other voice chat | anything clearly louder than normal talking |
| Game | Games and unknown apps | only extreme noise, so gunfire and explosions stay |
| Media | Browsers, music and video players | only extreme noise |
| Leave alone | Apps you never want touched | nothing |

The panel lists every app that has opened sound, and voice apps as soon as they are running. While it is open, the list is refreshed every second or two.

The small line on each level bar marks where that app gets stopped. It moves as the app's normal loudness changes. Someone who just talks loudly is let through after about three seconds. A music bot that is much louder than the call is accepted after 12 seconds to two minutes, or at once if you press "That was no earrape".

Clip recorders such as Medal replay other apps' sound silently. They are recognised and left alone.

To change how far an app is lowered, exit the program and edit `duck` in `%LOCALAPPDATA%\Anti-Earrape\settings.ini`. It is a percentage from 1 to 50.

You can also pause protection for 10 minutes or an hour from the tray menu.

## Delay mode (beta)

The switch is called "Delay voice chat (beta)" and it is off unless you turn it on.

Normally the first hundredth of a second of a blast still reaches you, because Windows has already played it by the time anything can react. With the delay on, you hear voice apps about 0.06 seconds late, and Anti-Earrape uses that time to cut the blast before it plays. In the tests, nothing of 12 full-scale blasts got through.

In a normal call you are unlikely to notice it, but it adds to whatever delay your voice app already has. Only apps in Voice mode are delayed. Games, browsers and music are not.

It takes over a few seconds after an app starts playing, in a pause between words if there is one, and skips about 0.15 seconds of sound as it does. The panel then says "Delayed" next to the app. Until then, and for an app that cannot be delayed, such as one that plays on two outputs at once, the normal protection works.

To do this, Anti-Earrape turns the app down until it cannot be heard and plays its sound itself. That has a few side effects:

- The Windows volume mixer shows the app at 0 %. Moving its slider there still works: the app takes the new volume, and a moment later the mixer shows 0 % again.
- Programs that record or stream one app at a time, such as OBS with application capture, get silence from it.
- If you share your whole screen with sound on Discord, the people in the call may hear themselves. Turn the delay off before you do.
- If your PC is so busy that Windows' sound stalls for more than about a hundredth of a second, you may hear a short skip.
- Some voice apps can turn other programs down while someone talks. Discord calls this Attenuation. Set it to 0, or it may turn down the voices too.

If Anti-Earrape is killed or crashes in this mode, the volume is back as fast as always. If it freezes, the sleeping copy ends it after about five seconds. After a crash or a freeze it starts again with the delay off.

## How fast and how light

Measured on Windows 11 with an i9-14900KF, playing blasts at random moments through a real output device:

| | |
|---|---|
| Blast that reaches your ears, Voice mode | 9.3 ms typical, 12.1 ms at worst |
| The same in Game and Media mode | 22 ms typical, 30 ms at worst |
| The same in Voice mode with the delay on | none of 12 blasts |
| Volume back after a one-off blast | about 0.45 s after it stops |
| CPU while an app plays | about 0.4 % of one core |
| CPU while nothing plays | none measurable |
| Memory | about 5 MB, plus 1.4 MB for the guard |

Game and Media mode wait for a second or third 10 ms step, because a gunshot or a drum hit is over by then and a blast is not. These figures are for full-scale noise. A less extreme sound takes longer to be sure about.

`tests/e2e.cpp` repeats the speed and CPU measurements on your own machine, at a level you cannot hear.

## What it cannot do

- **The first few milliseconds get through.** Windows mixes sound in 10 ms steps, and a new volume applies from the next step. You hear a short click where the blast would have been. For voice chat, [delay mode](#delay-mode-beta) closes that gap.
- **It turns down the whole app.** Windows gets one mixed stream from Discord, so everyone in the call is quiet for that moment, not only the person screaming.
- **It cannot reach apps that bypass the Windows mixer**, such as audio software using ASIO or exclusive mode.
- **It can be wrong.** Very loud, heavily distorted talking or music can set it off for a moment, and so can a scream far above the rest of the call. A blast that is only a little louder than normal talking can get through, because a shout is just as loud. A few apps do not let Windows share their sound. In those, very loud music can stay down for longer.
- **Screen readers cannot read the panel.** The tray menu has all the same controls and works with them.
- **It is not certified hearing protection.** Keep your overall volume sensible.

It needs 64-bit Windows 10 version 2004 or newer. So far it has been tested on Windows 11 only.

## Privacy

No sound is recorded, saved or sent. It is measured in memory and thrown away. It writes these to `%LOCALAPPDATA%\Anti-Earrape`:

- your settings
- a short list of apps that played sound, with their volumes
- how loud each voice app usually is
- `history.txt`, which has the time, the app and the loudness of everything it caught or nearly caught
- a new version, while it is waiting to be installed

These are numbers and program names. They stay on your PC. Outside that folder it only writes the "Start with Windows" entry, the one in the Start menu and, when it updates itself, the program file and the previous version next to it (`Anti-Earrape.exe.old`).

The only thing it uses the internet for is [updates](#updates). It asks GitHub for the newest version and says nothing about you or your PC except the version it runs, though GitHub sees your IP address like any website does. With "Update by itself" switched off it only goes online when you choose "Check for a new version".

The app does not inject anything into other programs or look into them. It uses the same Windows interface as the volume mixer, and asks Windows for the names of running programs so that it can list your voice apps.

## Build it yourself

You need Visual Studio 2022 or its Build Tools with "Desktop development with C++", which includes CMake. There are no other dependencies.

```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release
```

The program is then at `build\Release\Anti-Earrape.exe`.

To run the tests against a real audio device (one that is not your default output, if you have one):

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

Found a false alarm or something it keeps missing? [Open an issue](https://github.com/Jestriker/Anti-Earrape/issues) with the app's name, its mode, your sensitivity setting and the lines about it from `history.txt`.

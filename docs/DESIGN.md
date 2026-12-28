# Anti-Earrape design

## What it is for

Someone on voice chat (or a game, or a video) suddenly blasts painfully loud audio. Anti-Earrape turns that one app down before you can react, silences it if the blast keeps going, and puts the volume back when it ends. You should never have to touch a volume slider, and no app may ever be left turned down.

## Goals

- React to a blast on voice chat within one Windows audio engine period (10 ms by default), and within three for games and media.
- Turn down only the app that is blasting.
- Always give the volume back: after the blast, on exit, after a crash, after a power cut.
- Close to zero cost when idle and small when audio plays.
- Live in the tray. Start with Windows, and make that easy to switch off.

## Non-goals

- No driver, no virtual audio device, no injection into other processes. They risk anti-cheat bans and broken audio.
- Games are never delayed. A few hundredths of a second matter there.
- No recording, no telemetry. The network is used for updates only.
- It cannot pick out one person inside Discord. Windows only sees Discord's finished mix.
- Apps in WASAPI exclusive mode bypass the Windows mixer and cannot be protected.

## Measured facts the design relies on

Microsoft does not document most of these. They were measured on Windows 11 (build 26300) with inaudible test signals; `tests/e2e.cpp` re-checks the important ones.

| Fact | Result |
|---|---|
| Session peak meter vs. session volume | Read **before** volume and mute |
| Session peak meter behaviour | Rises at once, holds a peak for about 129 ms |
| Process loopback vs. session volume | Read **after** volume, arrives about 40 ms late |
| Endpoint loopback event | Fires on every engine pass (10 ms) with that pass's samples |
| Session volume change | Applies in about 0.1 ms to the next pass, with no fade |
| Audio that gets through when reacting on the same pass | median 4.7 ms, worst 9.8 ms, plus the time needed to recognise a blast (2.5 ms) |
| The finished engine, voice profile, 12 blasts at random moments | median 9.3 ms, worst 12.1 ms |
| The same for the game and media profiles, 6 blasts each | median 22 ms, worst 30 ms |
| Reacting by polling every 2 or 5 ms instead | Same leak, more wake-ups |
| Forcing a 7 ms engine period | No better, so there is no "turbo mode" |
| Volume 0.00001 (-100 dB) | Silent, and the app's samples can still be analysed |
| An app read at that volume, amplified back and played again | Differs from the original by -148 dB, arrives about 56 ms later including 5 ms look-ahead |

## How it works

One engine thread sleeps until Windows finishes an audio pass on an output device that has a playing app.

1. **Fast path.** Measure the loudness of the pass (K-weighted, over the last 10, 5 and 2.5 ms). If the output suddenly gained enough energy, read the per-app peak meters to see which app did it. Lower that app before the next pass.
2. **Exact path.** Each playing app also has a process loopback tap that gives its own samples about 40 ms later. This learns how loud the app normally is, confirms or cancels a fast-path decision, catches blasts hidden by other audio, and tells when the blast is over.
3. **Fallback.** If a tap is unavailable or silent (old Windows, some call streams), the peak meter decides together with the output's own level. While the app is at 5 %, the output still shows how loud it really is, as long as nothing else drowns it out, so loud music is let go again. Once it is silenced there is nothing to measure, and it is let go for a test after 4 seconds, then after longer waits of up to 30. A blast is caught again within a pass or two. Very loud music in a voice app can stay down between tests if something else is playing at the same time.

A clip recorder (Medal and similar) plays a silent copy of other apps' sound, so its meter jumps whenever theirs does. An app whose tap stays silent while its meter copies another app's is treated as a recorder and left alone, until its meter stops matching. Its meter lags a little, so nothing is compared for a quarter of a second after a volume has moved. An app that is turned down is never taken for one.

### When is it a blast?

`threshold = clamp(normal loudness + jump, floor, ceiling)`

"Normal loudness" follows roughly the 90th percentile of the app's recent levels. Evidence adds up per 10 ms block and grows with the square of how far the block is above the threshold, so a full-scale blast on voice chat triggers on its first block while a gunshot in a game does not trigger at all. Evidence fades over about 100 ms instead of being reset, so stuttering bursts are caught too.

In test signals, normal sound stays above -3 dB (K-weighted) for at most 40 ms at a time, even brickwalled music. Blasts stay there for as long as they last. That gap is what the tuning in `src/core/policy.cpp` relies on.

Apps are treated as voice, game or media, chosen from the program name and adjustable per app.

### Learning (voice apps)

Up to version 1.1.0 the floor was fixed at -16 dB, and normal loudness was whatever had been playing recently. Real Discord calls turned out to sit around -38 dB with loud moments near -22 dB. In a call like that a blast at -18 dB hurts and was ignored, and one that lasted became the new normal, so the next one was ignored as well.

For voice apps whose own samples can be read, this is what happens now:

- **Memory.** Each program has a histogram of how loud its sound has been, in 1 dB steps over about the last five minutes of sound. "Normal" is its 90th percentile. It is saved, and counts for less after a restart so that a new call can still move it.
- **One memory per process.** Discord plays the call from one process and its pings, join sounds and videos from another, at a different loudness. Each process learns for itself. For a new one, what is saved for the program is only a hint at first: it may be up to 6 dB louder than that, and the hint does not count until its own samples can be read. A ping out of silence is over by then. Once five seconds of its sound match the saved memory it takes that over, so a restarted Discord does not start from nothing. If they do not match, it needs two minutes of its own sound to replace what is saved. What the user said counts for all processes, from the start.
- **The threshold follows certainty.** With an empty memory it is 11 dB above normal and never below -16 dB. As the memory fills up it moves to 15 dB above normal, and the floor goes down to -22 dB.
- **Shape.** Clipped, squashed noise has peaks less than 5.5 dB above its average, talking has 10 to 20. Sound with that shape, or with a level that does not move, is already stopped 10 dB above normal, once it has lasted 0.45 seconds.
- **What is learned.** Nothing that sounds like a blast. A clean voice that stays loud is accepted after three seconds. Anything else has to play without a break for 12 seconds, and twice as long for every 3 dB beyond 10 dB above normal, up to two minutes. So a blast that goes on for minutes without a pause does get through in the end. The alternative is music that never comes back.
- **The user's word.** "Missed an earrape" moves that program's threshold down far enough to have caught it, 2 dB at least and 6 dB in all, and squashed sound no longer has to last 0.45 seconds but 0.2. "That was no earrape" moves it up and makes that level normal for a while. Turning the app down or up by hand at such a moment counts as a guess, moves it by 1 dB, and never by more than 3 dB in total.

Games, media and apps without readable samples are judged as before.

#### Why 15 dB

Version 1.2.0 stopped known apps from 11 dB above normal, and squashed sound from 7 dB once it had lasted 0.2 seconds. It was tested with made-up calls in which people talked and blasts went off, but nobody shouted, laughed or got pinged. In real use it turned down Discord's own notification sounds and the louder moments of ordinary calls.

The numbers were chosen again with the loudness curve of a real call (levels only, no sound was kept). In 23 minutes of sound 1.2.0 would have stepped in 29 times, mostly at 9 to 12 dB above normal and for less than a second. This version does not step in at all.

New made-up calls have shouts, yells, laughter, pings, join sounds and ringing in them. They are 6 to 14 dB above normal, as loud as a mild blast, so one or the other has to give:

| | 1.2.0 | now |
|---|---|---|
| Harmless sounds turned down | 324 of 504 | 56 of 504 |
| Blasts 16 dB or more above normal, stopped | all 128 | all 128 |
| Blasts 13 dB above normal, stopped | 47 of 48 | 41 of 48 |
| Blasts 11 dB above normal, stopped | all 48 | 22 of 48 |

All rows count what was stopped within 0.8 seconds. The numbers were tuned on these same calls, so expect a little worse. Of the 33 others, 4 were stopped later and 29 not at all. 20 of those were in the quietest call. "Missed an earrape" is there for them: it lowers both margins and the floor by up to 6 dB for that app.

The floor of -22 dB is about the level of the louder moments of talking in an ordinary call. In a call so quiet that a blast stays below it, the blast gets through until the user says that it was missed. Without a floor, the first person to speak up after minutes of faint background noise would be cut off.

Loud music in a call is held down until it is accepted, as before: up to 52 seconds.

### States

| State | Volume | Leaves when |
|---|---|---|
| Idle | user's volume | a blast is detected |
| Ducked | 5 % of the user's volume | the blast ends, or lasts 250 ms and becomes Muted (125 ms for a repeat; at once if even 5 % is louder than the app normally is; both need the app's own samples) |
| Muted | -100 dB | the blast ends |
| Releasing | fades back over 120 ms | done, or a new blast starts |

Repeated blasts lengthen the wait before release (150 ms up to 1.5 s), so spamming does not make the volume flutter. A level that is loud but below the ceiling slowly becomes the new normal, so an app that simply got louder is not kept down. Nothing above the ceiling is ever learned.

While an app is down, only sound that is loud *on average* counts as the blast going on. Music and shouting are loud at the hits and quiet in between. If a catch turns out to be like that, the app is released, and it has to be loud for one more pass before it is caught again. That lasts until it has been quieter for 30 seconds. If it is then loud on average, it is caught whatever the hits look like.

If the user moves an app's slider while it is turned down, the user wins: that becomes the volume and the app is left alone.

### Delay mode (beta, off by default)

The fast path can only react to sound that has already left. Delay mode is for people who would rather hear voice chat slightly late than hear the first 10 ms of a blast.

The voice app is held at 0.00001 of the user's volume. A relay thread reads it through a process loopback tap, amplifies it back, and plays it on the same output from Anti-Earrape's own session. In between, the sound passes the same detector as always plus 5 ms of look-ahead, so the volume is already down when the blast gets to the front of the queue. A limiter keeps everything else at or below the threshold while the detector is still making up its mind. As everywhere else, an app the user has turned down is judged as if it were at 100 %.

Reading at -100 dB makes a wrong volume dangerous: a session that is not held where it should be would come out 100 000 times too loud. These are the safeguards:

- Samples more than eight times full scale cannot come from the app. They are replaced by silence for 100 ms, and if they keep coming the relay is dropped.
- Whatever arrives, the output of the relay is never above full scale, and the limiter never lets its loudness past the threshold.
- An app is only held if its own samples could be read just before, all its sessions are on one output, and no other program in the mixer is its parent or child. Taps include child processes.
- The engine compares the app's peak meter with what the relay hears. If they disagree for about a second, or the relay stops making progress for 300 ms, or a call fails, the app goes back to its normal volume and the usual protection. The next try is a minute later, then two, and so on.
- Any change of the app's volume by someone else ends the hold at once, and that volume counts as the user's.

A process that freezes is worse here than elsewhere, because the held app would stay silent. While an app is held, the engine reports to the guard four times a second. If nothing comes for five seconds, the guard ends the program, restores the volumes and starts it again. After any restart by the guard, delay mode is switched off and stays off until the user turns it on.

The relay keeps 10 ms of sound queued. If Windows or the relay stalls for longer, the sound skips for 10 ms once, and the queue is that much longer from then on. In 16 rounds of nine seconds on a busy core with other work going on, this happened twice. A longer queue from the start would add its length to the delay for everyone, and one of the two stalls (23 ms) would have emptied that too.

Switching over loses about 150 ms of sound, so it waits up to three seconds for a pause between words, and an app stays held until it has been quiet for a minute.

### Never leave an app turned down

- Every playing app's volume is written to a small journal file **before** any blast, so saving it never delays a reaction. State changes are flushed right after.
- Normal exit, shutdown and log-off restore everything first.
- A second, sleeping copy of the program (the guard) waits for the main one to die. If it crashed or was killed, the guard restores the volumes, and restarts the app after a crash. The app watches the guard in turn and replaces it if it is ended.
- A copy that is started while another one runs asks that one to close and takes over. One that does not answer within four seconds is ended, and its guard restores the volumes.
- After a power cut, the next start reads the journal and restores each app as soon as it shows up in the mixer. A volume the user has changed since is left alone.
- Every lowered volume carries a fingerprint: it is rounded to x.xx37 %, which no slider produces. The journal can lag behind by a step or two when the program dies in the middle of a fade, but the fingerprint still tells the program's own volumes from the user's.
- If the journal cannot be written, protection carries on, the write is repeated every second and the tray and panel show a warning.

### Which output and which apps

The first start asks. Without an answer everything is guarded. If the chosen output is not connected, all are guarded, because being protected in the wrong place is better than not at all. If Windows uses another output than the chosen one, the panel says that this one is not guarded. Volumes that a crash left turned down are given back on every output.

### Updates

- The newest version number comes from where `releases/latest` redirects to. It must be a release of this project with a plain x.y.z version.
- The program is compared with the SHA-256 published in the same release, after the download and again before it is put in place. This catches damaged downloads. It does not protect against someone who controls the GitHub account.
- A running program cannot be overwritten but can be renamed. The old file becomes `Anti-Earrape.exe.old`, the new one takes its name and is started, and asks the old copy to close like any newer copy does.
- If the new one ends before it takes over, the old copy is still running and puts its file back. If it crashes twice within its first minute, its guard does the same. That version is then never installed again.
- It is installed when no app is playing sound, no app is turned down, and neither the panel nor the setup window is open.

## Approaches considered

| Approach | Why not |
|---|---|
| Virtual audio driver or APO with look-ahead | Zero leak, but needs a signed driver, can break audio and worries anti-cheat. Delay mode gets the same result for voice apps without one |
| Delaying every app | Games and videos would be out of step with the picture |
| Process loopback only | About 36 ms of blast gets through instead of about 8 ms |
| Peak meter only | Cannot tell a loud song from a distorted blast |
| **Engine-tick fast path + exact path (chosen)** | Fastest possible without a driver, and accurate |

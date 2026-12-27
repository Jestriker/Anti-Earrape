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

- No driver, no virtual audio device, no injection into other processes. Those would allow zero leak, but they risk anti-cheat bans and broken audio.
- No recording, no network access, no telemetry.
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

## How it works

One engine thread sleeps until Windows finishes an audio pass on an output device that has a playing app.

1. **Fast path.** Measure the loudness of the pass (K-weighted, over the last 10, 5 and 2.5 ms). If the output suddenly gained enough energy, read the per-app peak meters to see which app did it. Lower that app before the next pass.
2. **Exact path.** Each playing app also has a process loopback tap that gives its own samples about 40 ms later. This learns how loud the app normally is, confirms or cancels a fast-path decision, catches blasts hidden by other audio, and tells when the blast is over.
3. **Fallback.** If a tap is unavailable or silent (old Windows, some call streams), the peak meter decides together with the output's own level. While the app is at 5 %, the output still shows how loud it really is, as long as nothing else drowns it out, so loud music is let go again. Once it is silenced there is nothing to measure, and it is let go for a test after 4 seconds, then after longer waits of up to 30. A blast is caught again within a pass or two. Very loud music in a voice app can stay down between tests if something else is playing at the same time.

A clip recorder (Medal and similar) plays a silent copy of other apps' sound, so its meter jumps whenever theirs does. An app whose tap stays silent while its meter copies another app's is treated as a recorder and left alone, until its meter stops matching. An app that is turned down is never taken for one.

### When is it a blast?

`threshold = clamp(normal loudness + jump, floor, ceiling)`

"Normal loudness" follows roughly the 90th percentile of the app's recent levels. Evidence adds up per 10 ms block and grows with the square of how far the block is above the threshold, so a full-scale blast on voice chat triggers on its first block while a gunshot in a game does not trigger at all. Evidence fades over about 100 ms instead of being reset, so stuttering bursts are caught too.

In test signals, normal sound stays above -3 dB (K-weighted) for at most 40 ms at a time, even brickwalled music. Blasts stay there for as long as they last. That gap is what the tuning in `src/core/policy.cpp` relies on.

Apps are treated as voice, game or media, chosen from the program name and adjustable per app.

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

### Never leave an app turned down

- Every playing app's volume is written to a small journal file **before** any blast, so saving it never delays a reaction. State changes are flushed right after.
- Normal exit, shutdown and log-off restore everything first.
- A second, sleeping copy of the program (the guard) waits for the main one to die. If it crashed or was killed, the guard restores the volumes, and restarts the app after a crash. The app watches the guard in turn and replaces it if it is ended.
- After a power cut, the next start reads the journal and restores each app as soon as it shows up in the mixer. A volume the user has changed since is left alone.
- Every lowered volume carries a fingerprint: it is rounded to x.xx37 %, which no slider produces. The journal can lag behind by a step or two when the program dies in the middle of a fade, but the fingerprint still tells the program's own volumes from the user's.
- If the journal cannot be written, protection carries on, the write is repeated every second and the tray and panel show a warning.

## Approaches considered

| Approach | Why not |
|---|---|
| Virtual audio driver or APO with look-ahead | Zero leak, but needs a signed driver, can break audio and worries anti-cheat |
| Process loopback only | About 36 ms of blast gets through instead of about 8 ms |
| Peak meter only | Cannot tell a loud song from a distorted blast |
| **Engine-tick fast path + exact path (chosen)** | Fastest possible without a driver, and accurate |

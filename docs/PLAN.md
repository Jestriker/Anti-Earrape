# Implementation plan

**Goal:** the app described in [DESIGN.md](DESIGN.md).

**Architecture:** pure logic in `src/core` (no Windows headers, unit tested), Windows audio in `src/engine`, tray and panel in `src/app`.

**Constraints:** C++20, MSVC, static runtime, Windows SDK only, Windows 10 2004 or later, no admin rights, no network. All test audio is scaled to -60 dB so nothing is ever audible.

## Review focus

1. Discord closes or restarts while turned down: its next session must come back at the old volume.
2. The user drags a slider while the app is turned down: the user's value wins.
3. The app is killed in the middle of a blast: volumes come back without a restart.
4. A headset is unplugged during a blast: no crash, and the volume is restored when it returns.
5. Someone new simply talks louder than usual: they must not be kept down.

## Tasks

- [ ] 1. `core/levels`: K-weighted block loudness. Tests: 1 kHz sine and square levels, onset late in a block, silence, mono and multichannel.
- [ ] 2. `core/policy`: app profile from program name, thresholds per profile and sensitivity.
- [ ] 3. `core/detector`: the state machine. Tests: each state change, false alarm, spam, creeping level, no exact data, user override; speech, music and gunshot simulations.
- [ ] 4. `core/journal`: text format with checksum, and the decision "restore or leave alone". Tests: round trip, corrupt file, each recovery case.
- [ ] 5. `engine`: devices, sessions, taps, journal writer, recovery. `tests/e2e.cpp` against a real device with inaudible signals.
- [ ] 6. `app`: tray, panel, settings, start with Windows, guard process, single instance.
- [ ] 7. License, README, CI, release workflow.
- [ ] 8. End-to-end runs, crash tests, CPU and memory measurement, review.

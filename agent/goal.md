# Goal, and where to resume

To resume: read this file and `agent/record.md`, check `git status` and the running emulators, then go on with the
first open item. Tick items here when they are verified, not when they are written.

**Goal:** droidbox runs a full Android on Android phones and on Linux, x86_64 and arm64, fast and with low CPU, memory
and GPU use. It is published on GitHub, and proven from the published files.

## Open, in this order

1. [ ] **No-root app with Android 11 (`rootless/`) works well, full and lite; then push.** Works on the x86_64 emulator: install, home,
   touch, network, adb root, Firefox with 720p video, drawing by the phone's GPU. Still to test: sound and microphone, camera,
   the child process dialog, Stop, restart, data kept on update, Downloads, Chromium, a game, drawing without GPU (`files/no-gpu`),
   the lite app, and both roots on Linux again. Measure CPU and RAM in every test.
   The full version keeps Wi-Fi, Bluetooth and phone parts; lite leaves them out.
2. [ ] arm64 of it: build all parts with `DBX_ARCH=arm64`, 64-bit media programs from Google's image, test on GitHub's arm64 machine.
3. [x] Android 16 lite (`scripts/build_lite.sh`): starts on Linux x64, 400 MB idle (full: 493 MB). arm64 not started yet.
4. [ ] Rooted Android 16 app: rebuild; test again: start over adb keeps running after Home, restart with one tap. Fix: a changed Downloads
   file stays old in the guest; the guest's volume should be full.
5. [ ] GitHub release: Linux and rooted Android x64 + arm64, no-root Android, lite versions, checksums; each file below 2 GB.
   Download the APK from it, install, clear data, start fresh, verify. Remove the draft `draft-0`.
6. [ ] Bring `android-host` into `main`.
7. [ ] README: no-root app, child process limit of Android 12+, guest programs use the host's network directly, adb without a password on
   the phone's loopback address.
8. [ ] Last: intro video of about 1 minute, narrated with the Codex CLI's text to speech.

## Done

- [x] Repository public; new commits as ecooxai (`~/droidbox-work/commit.sh "MESSAGE"`)
- [x] arm64 builds for Linux and Android; Linux arm64 boots on an arm64 machine (GitHub run 52488090989, no GPU there)
- [x] x86_64 app on the emulator: install, boot, GPU, touch, camera, Downloads

## State of the no-root engine

Works on this Linux computer as an ordinary user, x86_64 (2026-12-29): Android 11 boots from empty data to its home screen,
`sys.boot_completed`=1 after about 8 s, 65 processes, 1.0 GB (PSS). Picture: `recimage/no-root-android11-home.png`.
Inside the Android app (x86_64) too, with the phone's GPU. arm64 compiles, has not run.
GPU: guest ANGLE -> Mesa Venus -> `venus.sock` -> virglrenderer in the app -> the phone's Vulkan driver. Buffers are AHardwareBuffers made
by `droidbox-gpu`; the guest holds a token for each. `scripts/build_android_gpu.sh` builds the parts.
Helpers in `~/droidbox-work/rootless/`: `cycle.sh SECONDS` (build, install, boot), `ff.sh URL`, `emumem.sh`, `emucpu.sh`, `stack.py`.

- `rootless/engine.c`: takes the place of each guest program, catches its system calls (seccomp, SIGSYS). File owners are kept in the
  attribute `user.droidbox.owner`; a bind mount of a folder becomes a link; other mounts do nothing.
- `rootless/binder.c`: our own binder, all state in one shared file. `rootless/tools/binder_state.py ROOT` shows who waits for whom and
  counts impossible states ("faults", must be 0).
- `rootless/prepare.sh` readies an unpacked root, `rootless/build.sh` compiles into `~/droidbox-work/rootless/ARCH/`.
- The guest is `~/droidbox-work/rootless/r11`. `~/droidbox-work/rootless/init-log.sh SECONDS` boots it for that time, in its own
  process namespace (init kills whole process groups: always do that here); never two at once. `in.sh 'COMMAND'` runs in it,
  `why.sh` sums up `logcat.txt`.
- The app must have targetSdk 28 to run programs from its own data. Android 12+ ends apps with more than 32 child processes unless
  the user turns that off: tell users, and cut the processes.

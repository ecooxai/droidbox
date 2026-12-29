# Goal, and where to resume

To resume: read this file and `agent/record.md`, check `git status` and the running emulators, then go on with the
first open item. Tick items here when they are verified, not when they are written.

**Goal:** droidbox runs a full Android on Android phones and on Linux, x86_64 and arm64, fast and with low CPU, memory
and GPU use. It is published on GitHub, and proven from the published files.

## Open

- [ ] Finish the test of the Android app on x86_64 (emulator-5580, guest adb port 5565): input, sound, mic, camera, Chromium with
      the WebGPU game, Firefox, an open-source game, CPU/RAM, Downloads both ways, Stop, clear data. Fix what it finds.
      2026-12-29: the tester (Sonnet subagent a61655b52c571d38f) was stopped at the usage limit before it reported; no results yet.
- [ ] arm64 app on the arm64 emulator (emulator-5584):
      `PORT=5566 WAIT=600 scripts/android/app.sh emulator-5584 ~/droidbox-work/android/arm64/droidbox-android-arm64.apk`
      2026-12-29: the emulator itself stopped about 8 minutes into its boot, before the app was installed; cause not looked into.
      Start it again with `~/droidbox-work/android/arm-up.sh` (`-wipe-data` for a fresh one).
- [x] (built 2026-12-29; the Linux one is tested, the APK is in `~/droidbox-work/release-work/android/x86_64` and still to test) x86_64 packages from the release image: `DBX_TAG=release scripts/build_android.sh && scripts/build_apk.sh`,
      `scripts/build_release.sh --package` (not while the x86_64 test uses the current APK)
- [ ] GitHub release: Linux x64 + arm64, Android x64 + arm64, each file below 2 GB. Then remove the draft `draft-0`.
- [ ] Download the APK from that release, install, clear data, start fresh, verify.
- [ ] Bring `android-host` into `main`.
- [ ] No-root engine (`rootless/`), Android 11 guest first; the rooted version stays on Android 16. Steps:
      guest shell, own binder, zygote, system services, home screen (software drawing, on Linux as an ordinary user): done 2026-12-29
      -> fewer services and processes -> run inside an Android app (targetSdk 28) -> screen with the phone's GPU, touch -> sound -> arm64.
      Tell users about the limit of 32 child processes on Android 12+.
- [ ] `agent/record.md`: times, results and measurements of the Android and arm64 work; pictures in `agent/recimage/`.
- [ ] Last: intro video of about 1 minute, narrated with the Codex CLI's text to speech.

## Done

- [x] Repository public; new commits as ecooxai (`~/droidbox-work/commit.sh "MESSAGE"`)
- [x] arm64 builds for Linux and Android; Linux arm64 boots on an arm64 machine (GitHub run 52488090989, no GPU there)
- [x] x86_64 app on the emulator: install, boot, GPU, touch, camera, Downloads

## State of the no-root engine

Works on this Linux computer as an ordinary user, x86_64 (2026-12-29): Android 11 boots from empty data to its home screen,
`sys.boot_completed`=1 after about 8 s, 65 processes, 1.0 GB (PSS). Picture: `recimage/no-root-android11-home.png`.
Not yet: inside an Android app, touch, the phone's GPU, sound output, network for guest apps. arm64 compiles, has not run.
The Bluetooth app of the guest crashes and is restarted again and again (no Bluetooth here): leave it out.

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

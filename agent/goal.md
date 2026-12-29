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
      (engine compiles, guest shell: done) -> servicemanager with our own binder -> zygote -> screen with the phone's GPU -> app.
      Tell users about the limit of 32 child processes on Android 12+.
- [ ] `agent/record.md`: times, results and measurements of the Android and arm64 work; pictures in `agent/recimage/`.
- [ ] Last: intro video of about 1 minute, narrated with the Codex CLI's text to speech.

## Done

- [x] Repository public; new commits as ecooxai (`~/droidbox-work/commit.sh "MESSAGE"`)
- [x] arm64 builds for Linux and Android; Linux arm64 boots on an arm64 machine (GitHub run 52488090989, no GPU there)
- [x] x86_64 app on the emulator: install, boot, GPU, touch, camera, Downloads

## State of the no-root engine

`rootless/engine.c` works on this Linux computer as an ordinary user, x86_64 (2026-12-29): guest shell with uid 0, links, scripts,
files, signals. 200 program starts take 1.4 s; a walk of /system takes 0.073 s against 0.011 s directly.
The guest's Java machine starts (`dalvikvm64 -showversion`), and its own `init` boots up to starting all
services (64-bit only), which then stop for lack of binder.
arm64 compiles but has not run. Not yet run inside an Android app. Next: our own binder (nothing provides `/dev/binder`), which
servicemanager and nearly all other services need. `rootless/prepare.sh` readies an unpacked root;
`~/droidbox-work/rootless/init-log.sh SECONDS` tries init in its own process namespace, with the log in `kmsg.txt` beside it.
Always use such a namespace on this computer: init kills whole process groups.
Start a guest program: `~/droidbox-work/rootless/x86_64/engine 0 ~/droidbox-work/rootless/r11 /system/bin/sh sh -c 'id'`
`rootless/build.sh` compiles it into `~/droidbox-work/rootless/ARCH/`.
The unpacked Android 11 guest is `~/droidbox-work/rootless/r11` (its apex modules are plain folders, so nothing needs mounting).
The app must have targetSdk 28 to run programs from its own data; `/dev/binder`'s manager is taken by the phone, hence our own binder.

Plan for the binder (`rootless/binder.c`, part of the engine, so still no extra process per call):
- State of all processes, nodes, references and transactions in one shared file mapped by each engine, behind one futex lock.
  Per process its receive buffer is a file too; senders map the receiver's buffer and copy once, as the kernel's binder does.
- Opening `/dev/{binder,hwbinder,vndbinder}` gives a Unix datagram socket: it can be polled (Looper needs that), a datagram
  wakes the receiver, and SCM_RIGHTS on it carries file descriptors. Threads waiting inside the ioctl sleep on a futex.
- Filter: trap only binder's ioctl numbers, and only mmap with PROT_READ and MAP_PRIVATE|MAP_NORESERVE, which libbinder uses;
  the graphics driver's ioctls stay direct.
- Death of a process: one watcher with a pidfd per process sends the death notices and dead replies.
- Order: servicemanager + `service list`, then hwservicemanager, then zygote and system_server. Cut the services to the needed ones
  (phantom process limit).

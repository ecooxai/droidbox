# Goal, and where to resume

To resume: read this file and `agent/record.md`, check `git status` and the running emulators, then go on with the
first open item. Tick items here when they are verified, not when they are written.

**Goal:** droidbox runs a full Android on Android phones and on Linux, x86_64 and arm64, fast and with low CPU, memory
and GPU use. It is published on GitHub, and proven from the published files.

## Open

- [ ] Finish the test of the Android app on x86_64 (emulator-5580, guest adb port 5565): input, sound, mic, camera, Chromium with
      the WebGPU game, Firefox, an open-source game, CPU/RAM, Downloads both ways, Stop, clear data. Fix what it finds.
- [ ] arm64 app on the arm64 emulator (emulator-5584):
      `PORT=5566 WAIT=600 scripts/android/app.sh emulator-5584 ~/droidbox-work/android/arm64/droidbox-android-arm64.apk`
- [ ] x86_64 packages from the release image: `DBX_TAG=release scripts/build_android.sh && scripts/build_apk.sh`,
      `scripts/build_release.sh --package` (not while the x86_64 test uses the current APK)
- [ ] GitHub release: Linux x64 + arm64, Android x64 + arm64, each file below 2 GB. Then remove the draft `draft-0`.
- [ ] Download the APK from that release, install, clear data, start fresh, verify.
- [ ] Bring `android-host` into `main`.
- [ ] No-root engine (`rootless/`), Android 11 guest first; the rooted version stays on Android 16. Steps:
      engine compiles -> guest shell -> servicemanager with our own binder -> zygote -> screen with the phone's GPU -> app.
      Tell users about the limit of 32 child processes on Android 12+.
- [ ] `agent/record.md`: times, results and measurements of the Android and arm64 work; pictures in `agent/recimage/`.
- [ ] Last: intro video of about 1 minute, narrated with the Codex CLI's text to speech.

## Done

- [x] Repository public; new commits as ecooxai (`~/droidbox-work/commit.sh "MESSAGE"`)
- [x] arm64 builds for Linux and Android; Linux arm64 boots on an arm64 machine (GitHub run 52488090989, no GPU there)
- [x] x86_64 app on the emulator: install, boot, GPU, touch, camera, Downloads

## State of the no-root engine

`rootless/engine.c` is a first version, never run yet. `rootless/build.sh` compiles it into `~/droidbox-work/rootless/ARCH/`.
The unpacked Android 11 guest is `~/droidbox-work/rootless/r11` (its apex modules are plain folders, so nothing needs mounting).
The app must have targetSdk 28 to run programs from its own data; `/dev/binder`'s manager is taken by the phone, hence our own binder.

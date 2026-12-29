# Goal, and where to resume

To resume: read this file and `agent/record.md`, check `git status` and the running emulators, then go on with the
first open item. Tick items here when they are verified, not when they are written.

**Goal:** droidbox runs a full Android on Android phones and on Linux, x86_64 and arm64, fast and with low CPU, memory
and GPU use. It is published on GitHub, and proven from the published files.

## Open, in this order

The user paused the rooted app: only the no-root app (Android 11) until they say otherwise.

1. [x] Rebuild the no-root roots and APKs (x86_64 + arm64, full + lite). The packed ones lack the Gallery fix, the arm64 camera server and
   the version mark: `rootless/build_root.sh [lite]`, then `scripts/build_apk.sh noroot [lite]`.
2. [ ] Test them: x86_64 lite incl. second start; on the phone (`adb -s 192.168.88.3:5555`) a fresh start, camera photo and video, sound,
   microphone, Downloads, CPU and memory; then the full edition. UI work goes to a Sonnet agent with low effort.
3. [x] Published and checked on the x86_64 emulator; open: the published arm64 APK on the phone, `draft-0` still to delete. GitHub release v1.0.0 with the no-root APKs and the intro video: download the APK from it, install, clear data, start fresh, verify.
   Remove the draft `draft-0`.
4. [ ] Bring `android-host` into `main`.
5. [ ] WebGL in the guest is slower than on the phone: 10,000 fish 13 fps against 28 fps. Find where the time goes.
6. [ ] Faster boot (13.7 s on the phone, the user hopes for 10 s), less memory (about 1.1 GB), turning the phone.
7. [ ] Paused: rooted app; Linux packages of 1.0.0 (lite Settings); before a second release `host/droidbox` must load a new `android.tar.zst`
   although an image of that name exists.
8. [x] Intro video: `~/droidbox-work/video/droidbox-intro.mp4`, built by `cues.json`, `web/film.html`, `render.mjs`, `music.py`, `mix.py` there.

## Done

- [x] Repository public; new commits as ecooxai (`~/droidbox-work/commit.sh "MESSAGE"`)
- [x] arm64 builds for Linux and Android; Linux arm64 boots on an arm64 machine (GitHub run 52488090989, no GPU there)
- [x] x86_64 app on the emulator: install, boot, GPU, touch, camera, Downloads

## State of the no-root engine

Works on this Linux computer as an ordinary user, x86_64 (2026-12-29): Android 11 boots from empty data to its home screen,
`sys.boot_completed`=1 after about 8 s, 65 processes, 1.0 GB (PSS). Picture: `recimage/no-root-android11-home.png`.
Inside the Android app (x86_64) too, with the phone's GPU. arm64 has run on GitHub's arm64 machine only.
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

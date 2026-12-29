# Progress record

Times are UTC, 2026-12-27, taken from command output (approximate where marked ~).

| Time | Progress |
| --- | --- |
| 17:50 | Started. Host: Ubuntu 22.04, kernel 6.8, 32 CPUs, Tesla T4 (NVIDIA 580.196.07, closed module). |
| ~17:51 | Read PocketNT. Why it is fast: no VM, guest code runs natively, only the kernel interface is supplied, and GPU/audio go over shared memory to a native host process. |
| ~17:53 | Chose the design: Android 16 userspace in a container on the host kernel (binder), with native host bridges for GPU, audio, mic and camera. Installed `linux-modules-extra`, loaded `binder_linux`. |
| 17:54 | Base image extracted: redroid 16.0.0 64-bit only (x86_64; arm64 also exists). First boot: crash loop. |
| ~17:56 | Cause 1: legacy iptables modules missing on the host. Loaded them. |
| 17:58 | Cause 2: `/data` on overlayfs breaks tombstoned. Uses a real directory now. |
| ~17:59 | Cause 3: kernel 6.8 has no ashmem and the stock gralloc cannot use memfd, so SurfaceFlinger aborts and restarts zygote, audio and netd with it. Fix in progress. |
| 18:08 | Host GPU renderer (virglrenderer with Venus) built from source. |
| 18:11 | Own guest graphics allocator on memfd works: SurfaceFlinger stays up. |
| 18:13 | **Android 16 boots to completion in 16 s from clean data, no service crash-looping** (software GPU, stock kernel). Needed one check in libcutils patched, in 9 files. |
| 18:17 | **Android runs in a window on display :100**, booted in 15 s. Own composer module, window app (SDL) and input agent. Drawing is still on the CPU (SwiftShader), about 20 to 47 fps while animating. |
| 18:41 | **Guest driver is on the real GPU**: Android reports "Venus (Tesla T4)". Boot hung at first: ANGLE polled a fence fd of -1 forever. The driver no longer offers exportable fences, so ANGLE waits on Vulkan fences. |
| 18:45 | **Android boots in 6 to 9 s and Settings scrolls at a steady 60 fps on the GPU** (1.5% janky frames). |
| 18:46 | CPU check found the window at 87% of a core: display `:100` only has emulated OpenGL (llvmpipe). It now copies the picture directly there: 24%. |
| 18:55 | **Chromium plays the WebGPU game (Spawn, Comet Night 7) at 60 fps**, WebGPU on Vulkan on the Tesla T4. A compute test returned 1M correct values. Mouse, wheel and keyboard work; games ignored keys until the agent also sent the physical key number. |
| 19:02 | **Sound and microphone work** through the host's PulseAudio (own audio module and host service). A 1 kHz tone from Chromium and a 440 Hz tone into its microphone both arrive without a single gap (`tests/audio.sh`, virtual devices). Output latency reported to Chromium: 69 to 80 ms. |
| 19:25 | **Camera works**: Camera app preview, photo (3840x2160 JPEG with Exif) and video (1080p H.264 at 30 fps with AAC sound), and `getUserMedia` in Chromium (1280x720, 27.7 fps in a 5 s test). Own camera provider in the guest, V4L2 service on the host; tested on a virtual camera (`vivid`), colour bars within 6 of 255 of the source in the last photo, video and preview. The video track starts about 1 s before its sound on the virtual mic. |
| 19:36 | **Chromium runs with its default drawing engine (Skia Graphite)**, no longer needing a flag to turn it off. It needs ETC2 textures, which NVIDIA desktop GPUs lack, so the guest driver now decodes them on the GPU while copying. All 10 ETC2/EAC formats match Mesa's CPU decoder on random blocks (72,466 pixels per format, `tests/etc2`). |
| 19:46 | **Launcher and release image**: `droidbox` starts everything, loads the kernel modules, and stops everything when the window closes. The release image has Firefox Nightly and Material Files, leaves out 23 parts that have no use here (`image/remove.txt`) and is packed with the host programs in one folder of 944 MB. First start with empty data: 10 s. |
| 19:52 | **Builds from nothing with one command** (`scripts/build_all.sh`): sources at fixed versions, all parts, release folder. Checked in an empty directory; the first try failed on the order of the steps. |
| 20:14 | **Release test round** by a Sonnet subagent. Good: Firefox (sites, sound, camera, mic, WebGL2 at 60 fps), Material Files, Camera, keyboard, installing apps, restart. Three defects: Gallery saw no storage, Settings > Storage crashed, rotated screens lay sideways. |
| 20:53 | **All three fixed**, and checked: Gallery shows the photo, the Storage page opens, and in all four rotations a tap opens the right item while the window takes the new shape. Also fixed: battery shown as 0 % and unplugged, console warning, IPv6 firewall rules (`xt_policy`), log flood, leftover sockets. |
| 21:02 | **The build made from nothing boots**: 8 s from empty data, both apps present, Storage page opens. |

## Android as host (branch `android-host`)

Times are UTC, 2026-12-29. Host: Google's Android 16 emulator, x86_64, 6 cores, 12 GB, kernel 6.6 (GKI), GPU: Tesla T4 through the emulator.

| Time | Progress |
| --- | --- |
| ~07:20 | The arm64 emulator refuses to run on an x86_64 computer; arm64 needs another way of testing. The x86_64 one runs with Vulkan on the Tesla T4. |
| ~07:30 | Design: the same guest, started as root by `droidbox-enter`. Phone kernels have no pid and user namespaces, so Docker's way does not work; it makes the mounts, network, cgroups and `/dev` itself. |
| 07:43 | **Android 16 boots on Android 16.** The last obstacle was a socket that adb's shell leaves open: every guest process got it, and zygote aborts on sockets it does not know. |
| 07:48 | **Home screen from empty data 32 s after start**, network validated, `adb root` and `su` work. Found by watching the CPU: init used 70% of a core for ever and storage stayed locked, because init only accepts its own "relabelled" answer from process 1. Fixed by a patch in `scripts/android_root.py`. |

CPU and memory (`scripts/android/usage.sh`; 100% = one of the phone's 6 cores; software drawing so far):

| Case | Phone, all processes | Memory |
| --- | --- | --- |
| Without guest | 7% | 10.6 GB available |
| Guest at the home screen, still | 9% | 9.9 GB available; the guest's cgroup holds 1.0 GB, caches included |

![](recimage/android-host-home.png)

## CPU and memory

`scripts/measure.sh`, 1280x720, 100% = one of 32 cores, memory in MiB.

| Case | Android | Venus | GPU service | Window | fps |
| --- | --- | --- | --- | --- | --- |
| Home screen, still | 9.5% / 467 | 8.6% / 313 | 0.8% / 39 | 3.2% / 55 | - |
| Settings, scrolling | 45.7% / 481 | 11.4% / 354 | 1.2% / 38 | 24.4% / 66 | 60.0 |
| Chromium, WebGPU game, old drawing engine | 104.2% / 1482 | 26.7% / 766 | 3.7% / 37 | 26.5% / 66 | 60.0 |
| Chromium, WebGPU game, Graphite | 107.7% / 1024 | 39.9% / 553 | 6.3% / 37 | 28.5% / 66 | 60.0 |
| Firefox, page still | 8.7% / 946 | - | - | - | - |
| Firefox, scrolling | 64% / 1150 | - | - | - | - |
| Firefox, WebGL2 | 58% / 1079 | - | - | - | 60 |

The game used 39% of the GPU and 632 MiB of its memory with the old engine, 36% and 471 MiB with Graphite. The Graphite run had a single tab and measured the title scene; the memory figures of the two runs may not be comparable.

## Screenshots

Taken from display `:100`, stored in `agent/recimage/`.

| Image | Shows |
| --- | --- |
| ![](recimage/01-home-in-window.png) | Launcher in the droidbox window (CPU drawing) |
| ![](recimage/02-app-drawer.png) | App drawer |
| ![](recimage/03-about-android16.png) | Settings, about page |
| ![](recimage/04-gpu-settings.png) | Settings drawn by the GPU at 60 fps |
| ![](recimage/05-webgpu-game.png) | WebGPU game in Chromium, 60 fps |
| ![](recimage/06-camera-app.png) | Camera app, live preview of the virtual camera |
| ![](recimage/07-chromium-camera.png) | The same camera in Chromium through `getUserMedia` |
| ![](recimage/08-chromium-graphite.png) | The game with Skia Graphite on |
| ![](recimage/09-firefox.png) | Firefox Nightly in the release image |
| ![](recimage/10-gallery.png) | Gallery with a photo and a video of the virtual camera |
| ![](recimage/11-portrait.png) | Portrait: the window turns with Android |

## Decisions and limits

- Test display is `:100` (user request).
- Builds use all cores (user request): `-j$(nproc)`, 32 here.
- Graphics buffers are shared memory (memfd) plus an image in GPU memory shared by opaque fd; a host service copies between them (0.3 to 1.5 ms at 720p). The driver's dma-buf support is not used: checking it was refused by the permission system, and it is not needed.
- Android SDK/NDK is not installed: the install step, which accepted the SDK licences, was refused. Building with open-source parts (clang, lld, AOSP headers) instead.
- Apps (user decision): tests use Chromium. The released image has only Firefox Nightly and an open-source file manager. Camera, mic and sound are tested on virtual devices.
- Chromium test (user request): unsafe WebGPU on, Vulkan backend, game https://www.spawn.co/@ecoo/comet-night-7, with CPU and memory measured.
- NVIDIA driver bug found (580.196.07): a shader does not compile ("NVVM compilation failed") if it samples a YUV image and the result is marked `RelaxedPrecision`, which ANGLE always does. Our virglrenderer drops that mark on NVIDIA; without it the camera preview crashed.
- Camera CPU use: the host service took 14 to 19% of one core, the guest's video encoder 59% while recording 1080p. The camera's largest photo size sets its mode, so a camera that is slow at that size also previews slowly (virtual one: 15 fps at 4K).
- ETC2 emulation: textures are stored uncompressed (RGB formats take 8 times the memory), and reading ETC2 data back from a texture is not supported (the driver logs it).
- Release apps: Firefox Nightly 164.0a1 of 2026-12-27 from Mozilla's archive and Material Files 1.7.5 from F-Droid, fixed by checksum in `scripts/fetch_apps.sh`.
- The container is privileged: Android's init mounts file systems and sets up cgroups, networking and binder itself. This is a compatibility layer, not a security boundary.
- The user limited this session to Linux as host; the Android phone version comes later.
- `/data` is a folder on the host's file system. vold expects project ids and a disk behind it, so a small library preloaded into vold (`guest/vold`) accepts the former and reports the file system's size for the latter. Space used per app is therefore counted by walking folders, and "used" in Settings includes the host's own files on that file system.
- Android turns itself off when it sees a present battery at 0 %. At boot it is told 100 % and plugged in; the level has to be set first (an early version had it last, and Android shut down after each boot). The host's real battery is not passed on.
- SurfaceFlinger's `Scheduler` log tag is off: it logged "Invalid present fence" at every frame. The guest has no fences; frames are finished when shown.
- Known limits: recorded video's sound starts 0.43 s late and ends about 0.7 s early; Firefox itself blocks WebGPU on Android; apps for ARM only do not run; with `GPU=guest` animation takes about 5 cores for 40 fps.

## Android phones as host, arm64 (branch `android-host`, 2026-12-29)

| UTC | Step | Result |
|---|---|---|
| before 08:24 | App for rooted Android phones, x86_64 emulator | Installs, unpacks in 2 to 3 s, boots in about 30 s, phone's own GPU driver; touch, camera preview (30 fps) and photo, Downloads both ways work |
| before 09:15 | Linux arm64 package on a GitHub arm64 machine | Boots in 15 s, Firefox runs, 0 crashes. No GPU there, so drawn on the CPU; sound not checked |
| 11:04 | Linux x64 release package built | 943 MB |
| 11:06 | x64 app with the release image built | 1314 MB, not tested yet |
| 11:07 | Finished Linux x64 package started from its tar, empty data | Boots in 10 s, GPU mode `host`, Firefox opens, 0 crashes, stops cleanly |
| 11:06 | No-root engine, Android 11 guest, on Linux as an ordinary user | Shell, Java machine and `init` run; services wait for our own binder, not written yet |
| 11:32 | No-root engine: own binder, file owners, network and audio services | `sys.boot_completed`=1, then the system crashes and restarts in a loop |
| 11:59 | No-root engine: binder gives work only to threads that serve, as the kernel does | One boot, system stays up, 0 binder faults |
| 12:04 | No-root engine: folders shown twice are links, start from empty data | Home screen, 65 processes, 1.0 GB (PSS). Only the Bluetooth app crashes |
| 12:03 | arm64 emulator without directly mapped graphics memory | Reached adb after 11 min, then crashed (its own segmentation fault), as in each try before. App not installed yet |
| 14:15 | No-root app: Android 11 drawn by the phone's GPU, full resolution | Home screen after 6 s, idle 0% CPU, 74 processes, 893 MB |
| 14:28 | No-root app: buffers of codecs stay open in the buffer service (75 ms -> 2 ms a frame) | Firefox plays 720p at 30 frames a second |

| Measured idle | CPU (100 = one core) | Memory |
|---|---|---|
| Guest in the app, x86_64 emulator | about 10 | about 1.9 GB |
| No-root app, x86_64 emulator, drawing by the CPU | 2 | 954 MB, 68 processes |
| No-root app, x86_64 emulator, drawing by the GPU | 0 | 893 MB, 74 processes |
| Linux arm64, GitHub machine | 0.65 | 1.2 GiB |
| Linux x64 release package, 8 s after leaving Firefox | 12.7, and the window about 7 averaged since its start | 1.14 GiB |

![](recimage/12-release-linux-x64.png)
![No-root Android 11 on Linux, started by an ordinary user](recimage/no-root-android11-home.png)

- The arm64 emulator runs in software on this x86 computer: slow, and it once ended during its boot without a message.

| Firefox plays a 720p H.264 video, no-root app | CPU (100 = one core) | Memory |
|---|---|---|
| Drawing by the CPU | 270 | 1983 MB |
| Drawing by the GPU | 134 to 164 | 1395 MB |

A large part of the 134 is the emulator's own GPU driver, which reads its pipe over and over while it waits (90 to 95% of the reads
are empty). Not measured on a real phone.

Rooted Android 16 app on the emulator, test of 2026-12-29 (Sonnet subagent), 100 = one core: idle about 7 with 2.75 GB; scrolling Settings
about 120, 2.7% late frames, 99% of frames within 27 ms; Firefox 720p about 165, 30 frames a second; SuperTuxKart about 147, 60 frames a second.
It found: a guest started over adb froze after Home, restart took two taps (both changed since, not tested again), a changed Downloads
file stays old in the guest, sound is quiet.

![Firefox plays a video in the no-root app, drawn by the GPU](recimage/noroot-gpu-firefox-video.png)
![Wikipedia in Firefox, no-root app](recimage/noroot-firefox-wikipedia.png)
![Home screen, no-root app](recimage/noroot-app-home.png)

Android 16 on Linux x64, lite and full with the same method, 2026-12-29 (memory is anon + shared, 100 = one core):

| Image | Boot | Idle | Firefox's first page open |
|---|---|---|---|
| Lite | 8 s | 0% CPU, 400 MB, 60 processes | 32% CPU, 806 MB, 65 processes |
| Full | 8 s | 0% CPU, 493 MB, 79 processes | 32% CPU, 936 MB, 85 processes |

![Lite (left) and full (right)](recimage/lite-and-full-android16-linux.png)

No-root Android 11 on GitHub's arm64 machine (Linux, no window, no phone GPU, sound not listened to), 2026-12-29:

| Version | Boot | Idle | MediaPlayer | Firefox |
|---|---|---|---|---|
| Full | 11 s | 0% CPU, 66 processes, 1037 MB | plays | installs, starts |
| Lite | 27 s | 0% CPU, 57 processes, 970 MB | plays | installs, starts |

Before this the media server could not start on arm64 (its library wants an older libaudioclient), which held up the BOOT_COMPLETED
broadcast for 60 s, twice. In a first run the media server also crashed once; `media_fit.c` stops that, no crash since. Lite waited for a media
program that it leaves out; since changed, 10 s on x86_64, not measured again on arm64.

![Firefox on arm64](recimage/noroot-arm64-firefox.png)

No-root Android 11 as an app on the x86_64 emulator with the phone's GPU, 2026-12-29 (100 = one core, memory is PSS of all processes).
The emulator's graphics driver busy-waits, so CPU while drawing is mostly its kernel time.

| What | Version | CPU | Memory |
|---|---|---|---|
| Idle at home | Full | 0% | 904 MB, 74 processes |
| Idle at home | Lite | 2% | 841 MB, 65 processes |
| Firefox plays 720p with sound (3 of 3 in lite) | Full / lite | 170% / 172-180% | 2077 / 1504-1527 MB |
| SuperTuxKart, 59 frames a second | Full | 195% | 1556 MB |
| Chromium, example.com, nothing moves | Full | 14% | 1332 MB |
| Chromium, Wikipedia with a pulsing dot | Full | 118% | 1317 MB |
| Chromium, Spawn's comet-night-7 (WebGPU, Vulkan) | Full | 255% | 1874 MB |

Fresh install, as a user does it: permission prompts, child process dialog, "Open settings" (About phone, then Developer options), the switch,
back: Android starts by itself. Then: Downloads shared both ways, `/sdcard` and settings kept by an update, media volume 15 of 15, Settings >
Connected devices opens, Stop ends all processes within 1 s, one touch starts again in 11 s.
Chromium was black before: our buffers named memory type 0, Dawn wants one in the GPU's own memory (`host/droidbox-gpu.c`).
Not measured: frame rate of the WebGPU game. The microphone gives sound to apps; a shell recorder with source MIC got zeros, cause unknown.

![Spawn game with WebGPU in Chromium, no-root app](recimage/noroot-spawn-webgpu.png)
![Chromium, no-root app](recimage/noroot-chromium.png)
![The child process switch; Android starts after it](recimage/noroot-child-process-switch.png)

## Packages of 1.0.0, 2026-12-29 (built 17:01-17:11 UTC, lite of Android 16 again at 17:37)

Android apps on the x86_64 emulator (Android 16, the PC's GPU). 100 = one core. Memory of the rooted guest is anon + shared; of the no-root
guest PSS of all processes, which counts files too: do not compare the two. "One touch" = after Stop, touching the screen, on existing data.
The emulator has no root manager; a small stand-in for `su` answered the rooted app.

| App | Fresh data to booted | One touch | Downloads, 11 checks | Idle at home | Camera | Firefox, 720p with sound |
|---|---|---|---|---|---|---|
| Rooted, full | 23 s | 12 s | pass | 1%, 449 MB, 80 processes | 47%, 496 MB | 108%, 768 MB |
| Rooted, lite | 23 s | 12 s | pass | 0%, 340 MB, 58 processes | 44%, 394 MB | 111%, 850 MB |
| No-root, full | 24 s | 12 s | pass | 0%, 924 MB, 74 processes | none | 168%, 1799 MB |
| No-root, lite | 24 s | 13 s | pass | 1%, 843 MB, 65 processes | none | 140%, 1770 MB |

- Downloads and video of the rooted lite app were measured with the build of 17:06; the later one differs only in the list of apps it switches off.
- Found and fixed: Android 16 lite started only once. It switched off `com.android.sdksandbox`, without which Android does not start again.
  Earlier tests always began with empty data. Restart on existing data is now part of the test.
- Found and fixed: a file changed on one side of Downloads stayed old on the other (caches of FUSE in guest and phone).
- Found and fixed: Settings > Connected devices crashed in lite; the entry is gone.
- The emulator itself ended once (18:02) when the no-root lite app was force-stopped while a video played. Cause unknown; it did not
  happen again in 2 repeats with the full app.
- Material Files and Firefox are installed and open. Not tested here: arm64, a real phone, a real root manager.

![Rooted lite: home after restart, camera](recimage/rooted-lite-restart-camera.png)
![Rooted lite: Settings](recimage/rooted-lite-settings.png)
![No-root: Firefox plays, two moments](recimage/noroot-release-video.png)

## No-root on the phone (Xiaomi MI 8, Android 15, Adreno 630), lite, 2026-12-29

| UTC | Step | Result |
|---|---|---|
| 19:50 | Start: from the tap to the home screen, read from a screen recording | 13.7 s |
| 20:03 | WebGL aquarium, 10,000 fish, canvas 1024x1024, Firefox Nightly 164.0a1 in droidbox, 10 s | 11 to 14 fps, mean 12.9 |
| 20:06 | The same in the phone's own Firefox Nightly 164.0a1 | 26 to 30 fps, mean 28.1 |
| | Idle | 1% CPU, 1111 MB, 72 processes |
| | Camera preview | 66% CPU, 1209 MB, 69 processes |
| | Gallery opens and shows the pictures in Download | works (was "no external storage available") |
| 20:17 | Intro video, 66 s, 1080p at 60 fps | done |

![Aquarium: droidbox left, the phone itself right (from the intro video)](recimage/phone-aquarium-guest-host.jpg)

## Release 1.0.0 published, 2026-12-29

| UTC | Step | Result |
|---|---|---|
| 20:29 | Full, x86_64 emulator, cleared data | up after 37 s, Downloads 11/11, idle 0%, 959 MB, second start 15 s |
| 20:39 | Release v1.0.0 public: no-root APKs, Linux packages, intro video | files downloaded again (APKs, video), checksums right |
| 20:43 | Lite as downloaded from GitHub, x86_64 emulator, cleared data | up after 33 s, Downloads 11/11, 863 MB, second start 14 s; 23% CPU about 25 s after the Downloads check, 5% a little later |

Not done: Firefox video in these two runs (its welcome page was in front), the published arm64 APKs on the phone.

![Lite from GitHub, fresh start](recimage/noroot-github-lite-fresh.png)

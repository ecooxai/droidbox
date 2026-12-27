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

## Screenshots

Taken from display `:100`, stored in `agent/recimage/`.

| Image | Shows |
| --- | --- |
| ![](recimage/01-home-in-window.png) | Launcher in the droidbox window (CPU drawing) |
| ![](recimage/02-app-drawer.png) | App drawer |
| ![](recimage/03-about-android16.png) | Settings, about page |

## Decisions and limits

- Test display is `:100` (user request).
- Builds use all cores (user request): `-j$(nproc)`, 32 here.
- GPU buffers will be plain shared memory (memfd). Whether the NVIDIA driver can export dma-bufs here is unknown: that check was refused by the permission system.
- Android SDK/NDK is not installed: the install step, which accepted the SDK licences, was refused. Building with open-source parts (clang, lld, AOSP headers) instead.
- Apps (user decision): Chromium in place of Chrome, an open-source file manager in place of CX File Explorer, Firefox from Mozilla. Camera, mic and sound are tested on virtual devices.

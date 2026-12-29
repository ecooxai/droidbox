<div align="center">

# droidbox

**Android, inside Android.**

A complete Android system that runs as an ordinary app on your phone. No root. No virtual machine. Also in a window on Linux.

[**Download**](https://github.com/ecooxai/droidbox/releases/latest) · [**Watch the intro (66 s)**](https://github.com/ecooxai/droidbox/releases/latest/download/droidbox-intro.mp4) · [How it works](#how-it-works) · [Build](#build)

[![A phone with a second Android lifting out of its screen](docs/hero.jpg)](https://github.com/ecooxai/droidbox/releases/latest/download/droidbox-intro.mp4)

</div>

## What it is

droidbox gives you a second Android with its own home screen, apps, settings and data, separate from those of your phone. Try an app without
putting it on your phone, or debug with adb and root on a phone that is not rooted. Google Play is not included; install apps from APK files.

- **No root, no virtual machine.** The guest's programs run directly on your processor.
- **Your phone's GPU** draws the guest, through Vulkan.
- **Camera, microphone, sound** and a shared **Downloads** folder.
- **adb and a root shell** inside the guest, from the first start.
- **Full or lite.** Lite leaves out Wi-Fi, Bluetooth, phone and printing services; the network works all the same.
- **Phones and Linux**, arm64 and x86_64.

![Start, dragging an icon, searching and scrolling in Firefox](docs/demo.gif)

*Recorded on a Xiaomi MI 8. The wait during the start is shown 5× faster; the stopwatch shows the real time.*

## Get started on a phone

1. Download [`droidbox-noroot-android-arm64.apk`](https://github.com/ecooxai/droidbox/releases/latest/download/droidbox-noroot-android-arm64.apk)
   or the [lite version, which runs fewer services](https://github.com/ecooxai/droidbox/releases/latest/download/droidbox-noroot-lite-android-arm64.apk). You need Android 11 or newer and about 3 GB of free storage.
2. Install and open it. On Android 12 and newer it leads you to one switch, [the limit on child processes](#run-on-android).
3. The first start unpacks Android. After that, one tap brings you to the guest's home screen.

## How fast it is

Lite edition on a Xiaomi MI 8 (Snapdragon 845, Android 15):

| | |
| --- | --- |
| From the tap to the home screen | 13.7 s |
| Idle | 1% of one processor core, 1.1 GB of memory |
| WebGL aquarium, 10,000 fish, in Firefox | 13 fps in droidbox, 28 fps directly on the phone |

![The aquarium in droidbox and directly on the phone](docs/aquarium.jpg)

Everyday use feels immediate; heavy 3D is still slower than on the phone itself. More measurements are in [`agent/record.md`](agent/record.md).

## How it works

Android's own programs run directly on the host's kernel, as Windows programs do in
[PocketNT](https://github.com/everettjf/PocketNT) on Android. Only the edges are bridged to small services on the host:

| Part | How |
| --- | --- |
| GPU | The guest's Vulkan driver (Mesa Venus) sends commands to a renderer on the host, which uses the real driver. OpenGL ES runs on it through ANGLE. Without a usable GPU, drawing is done on the CPU. |
| Screen, input | On a phone, straight to the app's window. On Linux, frames go through shared memory to an SDL window; mouse, wheel and keyboard go back |
| Sound, microphone | On a phone through the app; on Linux PulseAudio (or PipeWire's PulseAudio service) |
| Camera | On a phone the phone's cameras, through the app; on Linux V4L2 devices (`/dev/video*`) |
| adb | On from the start, at `127.0.0.1:5555` (Linux) or port 5566 (phone app) |

The release image contains Firefox Nightly and the file manager Material Files besides Android's own apps.

**Without root**, no container is possible. There an engine of our own (`rootless/engine.c`) starts each guest program inside the app, catches
the system calls that an app may not make and answers them itself. Android's binder, its way of talking between programs, is also our own
(`rootless/binder.c`), as an app gets no second one from the kernel. Everything else runs directly on the processor: nothing is emulated.

## Run on Android

Two apps, which can be installed side by side. Work on the rooted one is paused, and it is not in the release; it can be built from source.

| | `droidbox-noroot-android-ARCH.apk` | `droidbox-android-ARCH.apk` |
| --- | --- | --- |
| Root on the phone | **Not needed** | Needed |
| Android inside | 11 | 16 |
| Phone | Android 11 or newer | Android 16 |
| Free storage | about 3 GB | about 3 GB |
| GPU | The phone's, through Vulkan | The phone's own graphics driver |
| Camera inside | Yes | Yes |
| adb port | 5566 | 5565 |

ARCH is `arm64` for nearly all phones, `x86_64` for emulators and PCs. Each also comes as **lite** (`-lite`): without Wi-Fi, Bluetooth, phone,
printing and similar parts, and tuned for little memory. The network works in both.

Open the app; the first start unpacks Android, which takes a moment. In both, sound and microphone go through the app with the permissions you
give it, the phone's Download folder is also the guest's, and "Stop" in the notification ends the guest. Clearing the app's data or removing it
also removes the guest and all that is in it; an update keeps it.

**Child processes.** Android 12 and newer end the processes of an app that has more than 32, and a whole Android has about 60. The no-root app asks
you to turn that off: Developer options > "Disable child process restrictions" (Android 14 and newer), or from a computer
`adb shell settings put global settings_enable_monitor_phantom_procs false`.

**Network.** The guest of the no-root app uses the phone's network directly, with no network of its own in between: a server in the guest is
reached at the phone's address, and one on the phone at `127.0.0.1` in the guest. The rooted app's guest starts its own network services as
root, which must not change the phone's, so it has a small network of its own (`10.213.77.2`) that the phone passes on.

**adb and root inside.** From a computer, for the no-root app (5565 for the other):

```
adb forward tcp:5566 tcp:5566; adb connect 127.0.0.1:5566
adb -s 127.0.0.1:5566 root      # then connect again: a root shell in the guest
```

In the no-root app, "root" is only root inside the guest; for the phone it is an ordinary app. The port asks for no password and is open to
other apps on the phone, so stop the guest if you do not trust them.

The no-root app is tested on a Xiaomi MI 8 with Android 15 (arm64) and on an Android 16 emulator (x86_64). Other phones are untested.

Limits of the no-root app: apps that contain only 32-bit programs do not run; an app inside can read other apps' shared files, as
Android's storage rules are not enforced there; turning the phone does not turn the guest. If the phone's graphics driver cannot share its memory
with another program, drawing falls back to the CPU.

The rooted app: if the phone gives root only to adb, run the command that the app shows. The guest shares the phone's kernel and part of it
runs as root, so only run apps in it that you would trust on the phone.

## Run on Linux

Lite is the same without parts such as Bluetooth and the phone, for less memory (idle about 400 instead of 490 MB).

```
./droidbox          # Android in a window; closing the window stops it
./droidbox help     # other commands and settings
```

Needs an x86_64 or arm64 machine with Docker, zstd, a kernel with binder (Ubuntu: `linux-modules-extra-$(uname -r)`), and the
libraries SDL2, PulseAudio, libyuv, libturbojpeg and Vulkan. Loading kernel modules on the first start asks for root.

The container is privileged and Android's data belongs to Android's own users, so only run apps you would trust on
this machine. On x86_64, apps that contain only ARM code do not run.

## Build

```
sudo apt install clang-15 lld-15 llvm-15 libc++-15-dev libc++abi-15-dev default-jdk-headless dalvik-exchange \
    bison flex glslang-tools pkg-config python3-venv libsdl2-dev libpulse-dev libyuv-dev libturbojpeg0-dev \
    libvulkan-dev libepoxy-dev libdrm-dev libgbm-dev libegl-dev docker.io zstd unzip curl apksigner
scripts/build_all.sh            # DBX_ARCH=arm64 before it builds for arm64
```

Sources and results go to `~/droidbox-work` (`DBX_WORK`); the finished folder is `out/ARCH/droidbox-linux-ARCH`.
For the Android app, with the Android SDK (platform 36, build-tools 36.0.0, NDK 28.2) in `~/droidbox-work/sdk`:
`DBX_TAG=release scripts/build_android.sh && scripts/build_apk.sh`, for lite `scripts/build_lite.sh`, then
`DBX_TAG=release-lite scripts/build_android.sh && scripts/build_apk.sh root lite`. The no-root app:
`rootless/build.sh && rootless/build_root.sh && scripts/build_apk.sh noroot`, each of the last two with `lite` at the end for lite. Its guest is redroid's
Android 11; for arm64, whose image has 32-bit media programs, `rootless/media64.sh` takes 64-bit ones from Google's emulator image.
For development, `scripts/run_dev.sh` runs the image without the release's changes on display `:100`.

`agent/record.md` has the history, measurements and known limits.

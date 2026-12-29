# droidbox

A full Android in a window on Linux, or in an app on an Android phone, without a virtual machine. On a phone it needs no root
(Android 11 inside) or uses root (Android 16 inside).

Android's own programs run directly on the host's kernel in a container, as Windows programs do in
[PocketNT](https://github.com/everettjf/PocketNT) on Android. Only the edges are bridged to small services on the host:

| Part | How |
| --- | --- |
| GPU | The guest's Vulkan driver (Mesa Venus) sends commands to a renderer on the host, which uses the real driver. OpenGL ES runs on it through ANGLE. Without a usable GPU, drawing is done on the CPU. |
| Screen, input | Frames go through shared memory to an SDL window; mouse, wheel and keyboard go back |
| Sound, microphone | PulseAudio (or PipeWire's PulseAudio service) |
| Camera | V4L2 devices (`/dev/video*`) |
| adb | On from the start, at `127.0.0.1:5555` |

The release image contains Firefox Nightly and the file manager Material Files besides Android's own apps.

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

## Run on Android

Two apps, which can be installed side by side:

| | `droidbox-noroot-android-ARCH.apk` | `droidbox-android-ARCH.apk` |
| --- | --- | --- |
| Root on the phone | **Not needed** | Needed |
| Android inside | 11 | 16 |
| Phone | Android 11 or newer | Android 16 |
| Free storage | about 3 GB | about 3 GB |
| GPU | The phone's, through Vulkan | The phone's own graphics driver |
| Camera inside | No | Yes |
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

The no-root app is tested on Android 16 (emulator, x86_64); its arm64 guest was started on an arm64 Linux machine, not yet on a phone.

Limits of the no-root app: no camera; apps that contain only 32-bit programs do not run; an app inside can read other apps' shared files, as
Android's storage rules are not enforced there; turning the phone does not turn the guest. If the phone's graphics driver cannot share its memory
with another program, drawing falls back to the CPU.

The rooted app: if the phone gives root only to adb, run the command that the app shows. The guest shares the phone's kernel and part of it
runs as root, so only run apps in it that you would trust on the phone.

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

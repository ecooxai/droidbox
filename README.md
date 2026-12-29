# droidbox

Android 16 in a window on Linux, or in an app on an Android phone, without a virtual machine.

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

```
./droidbox          # Android in a window; closing the window stops it
./droidbox help     # other commands and settings
```

Needs an x86_64 or arm64 machine with Docker, zstd, a kernel with binder (Ubuntu: `linux-modules-extra-$(uname -r)`), and the
libraries SDL2, PulseAudio, libyuv, libturbojpeg and Vulkan. Loading kernel modules on the first start asks for root.

The container is privileged and Android's data belongs to Android's own users, so only run apps you would trust on
this machine. On x86_64, apps that contain only ARM code do not run.

## Run on Android

Install `droidbox-android-arm64.apk` (or `-x86_64`) and open droidbox. The first start unpacks Android, which takes a
moment; then it asks for root and starts. Needs a **rooted** phone with Android 16 and about 3 GB of free storage.
Older versions of Android are not supported yet.

| Part | How |
| --- | --- |
| GPU | The guest uses the phone's own graphics driver |
| Screen | The guest's finished picture is handed to the phone's display system without being copied |
| Sound, microphone, camera | Through the app, with the permissions you give it |
| Downloads | The phone's Download folder is also the guest's |
| adb | From a computer: `adb forward tcp:5565 tcp:5565; adb connect 127.0.0.1:5565`, then `adb -s 127.0.0.1:5565 root` for a root shell |

If the phone gives root only to adb, run the command that the app shows. "Stop" in the notification ends the guest;
clearing the app's data or removing it also removes the guest and all that is in it. The guest shares the phone's
kernel and part of it runs as root, so only run apps in it that you would trust on the phone.

## Build

```
sudo apt install clang-15 lld-15 llvm-15 libc++-15-dev libc++abi-15-dev default-jdk-headless dalvik-exchange \
    bison flex glslang-tools pkg-config python3-venv libsdl2-dev libpulse-dev libyuv-dev libturbojpeg0-dev \
    libvulkan-dev libepoxy-dev libdrm-dev libgbm-dev libegl-dev docker.io zstd unzip
scripts/build_all.sh            # DBX_ARCH=arm64 before it builds for arm64
```

Sources and results go to `~/droidbox-work` (`DBX_WORK`); the finished folder is `out/ARCH/droidbox-linux-ARCH`.
For the Android app, with the Android SDK (platform 36, build-tools 36.0.0, NDK 28.2) in `~/droidbox-work/sdk`:
`DBX_TAG=release scripts/build_android.sh && scripts/build_apk.sh`.
For development, `scripts/run_dev.sh` runs the image without the release's changes on display `:100`.

`agent/record.md` has the history, measurements and known limits.

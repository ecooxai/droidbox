# droidbox

Android 16 in a window on Linux, without a virtual machine.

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

## Run

```
./droidbox          # Android in a window; closing the window stops it
./droidbox help     # other commands and settings
```

Needs an x86_64 machine with Docker, zstd, a kernel with binder (Ubuntu: `linux-modules-extra-$(uname -r)`), and the
libraries SDL2, PulseAudio, libyuv, libturbojpeg and Vulkan. Loading kernel modules on the first start asks for root.

The container is privileged and Android's data belongs to Android's own users, so only run apps you would trust on
this machine. Apps that contain only ARM code do not run.

## Build

```
sudo apt install clang-15 lld-15 llvm-15 libc++-15-dev libc++abi-15-dev default-jdk-headless dalvik-exchange \
    bison flex glslang-tools pkg-config python3-venv libsdl2-dev libpulse-dev libyuv-dev libturbojpeg0-dev \
    libvulkan-dev libepoxy-dev libdrm-dev libgbm-dev libegl-dev docker.io zstd unzip
scripts/build_all.sh
```

Sources and results go to `~/droidbox-work` (`DBX_WORK`); the finished folder is `out/x86_64/droidbox-linux-x86_64`.
For development, `scripts/run_dev.sh` runs the image without the release's changes on display `:100`.

`agent/record.md` has the history, measurements and known limits.

#!/system/bin/sh
# Chooses droidbox's modules before SurfaceFlinger starts (called by redroid's init script).
#   guest: SwiftShader on the CPU, needs nothing from the host
#   host:  Venus, which forwards Vulkan to droidbox's renderer on the host
setprop ro.hardware.gralloc droidbox
setprop ro.hardware.hwcomposer droidbox
setprop ro.hardware.egl angle
setprop ro.hardware.audio.primary droidbox
if [ "$(getprop ro.boot.redroid_gpu_mode)" = host ]; then
    setprop ro.hardware.vulkan virtio
else
    setprop ro.hardware.vulkan pastel
fi

#!/system/bin/sh
# Chooses droidbox's modules before SurfaceFlinger starts (called by redroid's init script).
#   guest: SwiftShader on the CPU, needs nothing from the host
#   phone: the driver of the Android phone that is the host (see android/native/enter.c)
#   host:  Venus, which forwards Vulkan to droidbox's renderer on the host
setprop ro.hardware.gralloc droidbox
setprop ro.hardware.hwcomposer droidbox
setprop ro.hardware.audio.primary droidbox
case "$(getprop ro.boot.redroid_gpu_mode)" in
phone)
    setprop ro.hardware.egl "$(getprop ro.boot.phone_egl)"
    setprop ro.hardware.vulkan "$(getprop ro.boot.phone_vulkan)"
    ;;
host)
    setprop ro.hardware.egl angle
    setprop ro.hardware.vulkan virtio
    ;;
*)
    setprop ro.hardware.egl angle
    setprop ro.hardware.vulkan pastel
    ;;
esac

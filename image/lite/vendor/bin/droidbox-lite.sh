#!/system/bin/sh
# Switches off apps that the lite version does without; what is switched off stays so. Users can switch them on again.
# Not com.android.sdksandbox: Android does not start again when it is off.
done=/data/local/.droidbox-lite-1
[ -e $done ] && exit
have=$(cmd package list packages)
for p in com.android.bluetooth com.android.adservices.api com.android.ondevicepersonalization.services com.android.federatedcompute.services \
    com.android.healthconnect.controller com.android.health.connect.backuprestore com.android.cellbroadcastreceiver com.android.cellbroadcastreceiver.module \
    com.android.cellbroadcastservice com.android.devicelockcontroller com.android.imsserviceentitlement com.android.rkpdapp com.android.nfc \
    com.android.uwb.resources com.android.virtualmachine.res; do
    case "$have" in *":$p"*) cmd package disable-user --user 0 $p ;; esac
done
# Idle apps kept in memory
cmd device_config put activity_manager max_cached_processes 6
cmd device_config set_sync_disabled_for_tests persistent
echo 1 > $done

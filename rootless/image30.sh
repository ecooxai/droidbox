# Sourced: gets Google's Android 11 emulator image (the open-source one, "default") and takes 64-bit programs out of it.
# $D is where its parts lie.
D=$DBX_WORK/dl/g30/$DBX_ARCH; mkdir -p "$D"
case $DBX_ARCH in
x86_64) _zip=x86_64-30_r10.zip _dir=x86_64 _sha=8d591034a4244a920d7a3ec274bb1734dd6474a3d8c11d0fce902010db3a13aa ;;
arm64) _zip=arm64-v8a-30_r02.zip _dir=arm64-v8a _sha=cb50112cf2dd234a71e2a29b0241c23dbb37dd5fc3156c68cc9c49d0f58ad304 ;;
esac
[ -f "$D/s.zip" ] || { curl -fL -o "$D/s.zip.new" "https://dl.google.com/android/repository/sys-img/android/$_zip"; mv "$D/s.zip.new" "$D/s.zip"; }
[ -f "$D/.unpacked" ] || {
    echo "$_sha  $D/s.zip" | sha256sum -c --quiet
    unzip -qo "$D/s.zip" -d "$D"
    python3 -I "$DBX_REPO/rootless/tools/unsuper.py" "$D/$_dir/system.img" "$D" > "$D/log"
    : > "$D/.unpacked"
}
take() { # FILE below /system, MODE
    debugfs -R "dump /system/$1 $R/system/$1.new" "$D/system.img" 2>/dev/null
    [ -s "$R/system/$1.new" ] || { rm -f "$R/system/$1.new"; echo "not in the image: $1" >&2; return 1; }
    rm -f "$R/system/$1"; mv "$R/system/$1.new" "$R/system/$1"; chmod "$2" "$R/system/$1"; echo "took $1"
}
# Libraries for vendors are not for the system's own programs
have() { compgen -G "$R/system/lib64/$1" > /dev/null || compgen -G "$R/system/lib64/bootstrap/$1" > /dev/null || compgen -G "$R/system/apex/*/lib64/$1" | grep -qv /com.android.vndk || compgen -G "$R/system/apex/*/lib64/bionic/$1" > /dev/null; }
take_programs() { # PROGRAMS below /system, with the libraries that the root lacks
    local todo=("$@") f l
    for f in "$@"; do take "$f" 755; done
    while [ ${#todo[@]} -gt 0 ]; do
        f=${todo[0]}; todo=("${todo[@]:1}")
        for l in $(readelf -d "$R/system/$f" | sed -n 's/.*NEEDED.*\[\(.*\)\]/\1/p'); do
            have "$l" || { take "lib64/$l" 644; todo+=("lib64/$l"); }
        done
    done
}

#!/bin/bash
# local_build.sh: the release APK with libmain.so built from the player's own default.xbe (WSL). Unlike the CI build
# (build_apk.sh), which reuses the upstream release's libmain.so, this one carries the native changes of this tree
# (the 2x / 4x resolution rows in app_menu.c, ...). libmain.so contains the game's recompiled code: this is for
# the player who built it.
# Needs (all under $H2A, default ~/h2a): android-ndk-r27c, openssl, sdl2 (static android-arm64), shaderc (ndk-build),
# sdk (build-tools;35.0.0, platforms;android-34), SDL2-2.30.9 (source), adrenotools (git clone --recursive
# https://github.com/bylaws/libadrenotools: custom Vulkan drivers), and src/recomp/gen made from the player's XBE.
# Environment: PATCHES (folder with default.xbe.tu15.h2p and downloader.xbe.tu15.h2p), KEYSTORE (PKCS12),
# KEYSTORE_PASSWORD, KEY_ALIAS, KEY_PASSWORD, VERSION_CODE (above the last release's), VERSION_NAME (optional), OUT
# (the APK to write).
set -euo pipefail
H2A=${H2A:-$HOME/h2a}
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)                 # halo2-native-tu15
APP=$ROOT/android/app
NDK=$H2A/android-ndk-r27c
BT=$H2A/sdk/build-tools/35.0.0
JAR=$H2A/sdk/platforms/android-34/android.jar
SDL=$H2A/SDL2-2.30.9
B=$H2A/build
W=$(mktemp -d)
mkdir -p "$W/classes" "$W/gen" "$W/stage"

cmake -S "$ROOT/android" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-33 -DH2_OPENSSL=$H2A/openssl -DH2_SDL2=$H2A/sdl2 -DH2_SHADERC=$H2A/shaderc \
    -DH2_RECOMP_DIR="$ROOT/src/recomp" -DH2_APP=ON -DH2_TEXTURE_PAYLOAD="$ROOT/android/texture_payload_rev4.iss" -DH2_ADRENOTOOLS=$H2A/adrenotools > "$H2A/config.log"
cmake --build "$B" --target main h2setup -j"$(nproc)"

"$BT/aapt2" compile --dir "$APP/res" -o "$W/res.zip"
# the manifest's own versionCode / versionName win over aapt2's flags: set them in a copy
sed -E -e "s/android:versionCode=\"[0-9]+\"/android:versionCode=\"${VERSION_CODE:?}\"/" \
    ${VERSION_NAME:+-e "s/android:versionName=\"[^\"]*\"/android:versionName=\"$VERSION_NAME\"/"} \
    "$APP/AndroidManifest.xml" > "$W/AndroidManifest.xml"
"$BT/aapt2" link -I "$JAR" --manifest "$W/AndroidManifest.xml" -o "$W/base.apk" --java "$W/gen" "$W/res.zip" \
    --auto-add-overlay
javac -nowarn --release 11 -cp "$JAR" -d "$W/classes" \
    $(find "$SDL/android-project/app/src/main/java" -name '*.java') $(find "$APP/java" "$W/gen" -name '*.java')
"$BT/d8" --release --min-api 33 --lib "$JAR" --output "$W/stage" $(find "$W/classes" -name '*.class')
NDKBIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
$NDKBIN/llvm-strip --strip-debug -o "$W/libmain.so" "$B/libmain.so"
$NDKBIN/llvm-strip --strip-debug -o "$W/libh2setup.so" "$B/libh2setup.so"
mkdir -p "$W/hooks"
for h in hook_impl main_hook file_redirect_hook gsl_alloc_hook; do
    $NDKBIN/llvm-strip --strip-debug -o "$W/hooks/lib$h.so" "$B/adrenotools/src/hook/lib$h.so"
done

python3 - "$W" "$ROOT" "$PATCHES" <<'PY'
import sys, zipfile, shutil, glob, os
w, root, patches = sys.argv[1:4]
shutil.copy(f"{w}/base.apk", f"{w}/unsigned.apk")
with zipfile.ZipFile(f"{w}/unsigned.apk", "a", zipfile.ZIP_DEFLATED) as z:
    z.write(f"{w}/stage/classes.dex", "classes.dex")
    z.write(f"{w}/libmain.so", "lib/arm64-v8a/libmain.so")
    z.write(f"{w}/libh2setup.so", "lib/arm64-v8a/libh2setup.so")
    for h in sorted(glob.glob(f"{w}/hooks/*.so")):      # libadrenotools: the custom Vulkan driver hooks
        z.write(h, "lib/arm64-v8a/" + os.path.basename(h))
    z.write(f"{root}/android/shader_keys_android.bin", "assets/apk_shader_keys.bin")
    z.write(f"{root}/android/shader_vs_pack.bin", "assets/apk_shader_vs_pack.bin")
    h2ps = sorted(glob.glob(os.path.join(patches, "*.tu15.h2p")))
    if len(h2ps) < 2: sys.exit("local_build.sh: the *.tu15.h2p patches were not found in PATCHES")
    for p in h2ps: z.write(p, "assets/patches/" + os.path.basename(p))
PY
"$BT/zipalign" -p -f 4 "$W/unsigned.apk" "$W/aligned.apk"
"$BT/apksigner" sign --ks "$KEYSTORE" --ks-type pkcs12 --ks-pass env:KEYSTORE_PASSWORD --ks-key-alias "$KEY_ALIAS" \
    --key-pass env:KEY_PASSWORD --out "$OUT" "$W/aligned.apk"
"$BT/apksigner" verify --print-certs "$OUT" | head -2
ls -la "$OUT"

#!/bin/bash
# build_apk.sh <upstream apk> <upstream source tree> <out apk>: the CI's release APK (see .github/workflows/android-release.yml).
# Java, manifest and resources are built here (the upstream tree at the release tag, with ci/*.patch applied and this
# tree's icon resources over it, as app/build_apk.sh does without Gradle); libmain.so, libh2setup.so and the assets
# come from the upstream APK, as they are made from the player's own game executable. Signed with the release key.
# Environment: ANDROID_HOME, SDL_SRC (SDL2 source tree), VERSION_CODE, KEYSTORE (PKCS12), KEYSTORE_PASSWORD, KEY_ALIAS,
# KEY_PASSWORD, H2SETUP_SO (optional: our libh2setup.so, the first-run importer, in place of the upstream one).
set -euo pipefail
UPAPK=$1; SRC=$2; OUT=$3
HERE=$(cd "$(dirname "$0")" && pwd)
APP=$SRC/halo2-native-tu15/android/app
BT=$ANDROID_HOME/build-tools/35.0.0
JAR=$ANDROID_HOME/platforms/android-34/android.jar
W=$(mktemp -d)
mkdir -p "$W/classes" "$W/gen" "$W/stage"

# our changes over the upstream release: the install-location choice, the icon
for p in "$HERE"/*.patch; do git -C "$SRC" apply --whitespace=nowarn "$p"; done
cp -r "$HERE"/../app/res/drawable "$HERE"/../app/res/mipmap-* "$APP/res/"

"$BT/aapt2" compile --dir "$APP/res" -o "$W/res.zip"
"$BT/aapt2" link -I "$JAR" --manifest "$APP/AndroidManifest.xml" -o "$W/base.apk" --java "$W/gen" "$W/res.zip" \
    --auto-add-overlay --replace-version --version-code "$VERSION_CODE"
javac -nowarn --release 11 -cp "$JAR" -d "$W/classes" \
    $(find "$SDL_SRC/android-project/app/src/main/java" -name '*.java') $(find "$APP/java" "$W/gen" -name '*.java')
"$BT/d8" --release --min-api 33 --lib "$JAR" --output "$W/stage" $(find "$W/classes" -name '*.class')

python3 - "$W" "$UPAPK" "${H2SETUP_SO:-}" <<'PY'
import sys, zipfile, shutil
w, up, mine = sys.argv[1:4]
shutil.copy(f"{w}/base.apk", f"{w}/unsigned.apk")
with zipfile.ZipFile(f"{w}/unsigned.apk", "a", zipfile.ZIP_DEFLATED) as z, zipfile.ZipFile(up) as u:
    z.write(f"{w}/stage/classes.dex", "classes.dex")
    n = 0
    for i in u.infolist():
        if mine and i.filename == "lib/arm64-v8a/libh2setup.so":
            continue                       # ours, below
        if i.filename.startswith(("lib/", "assets/")):
            z.writestr(i, u.read(i), compress_type=i.compress_type)
            n += 1
    if mine:
        z.write(mine, "lib/arm64-v8a/libh2setup.so")
        n += 1
    assert any(x.filename == "lib/arm64-v8a/libmain.so" for x in u.infolist()), "no libmain.so in the upstream APK"
    print("copied", n, "entries (lib/, assets/) from the upstream APK")
PY
"$BT/zipalign" -p -f 4 "$W/unsigned.apk" "$W/aligned.apk"
"$BT/apksigner" sign --ks "$KEYSTORE" --ks-type pkcs12 --ks-key-alias "$KEY_ALIAS" \
    --ks-pass env:KEYSTORE_PASSWORD --key-pass env:KEY_PASSWORD --out "$OUT" "$W/aligned.apk"
"$BT/apksigner" verify --print-certs "$OUT"
rm -rf "$W"

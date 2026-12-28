#!/bin/bash
# scripts/android/inside.sh <out dir> <keystore>: what build.sh runs in the container. Without Gradle: Pocket Native's way.
set -euo pipefail
out=$1 key=$2 w=build/android app=android/app
version=$(sed -n 's/^version = "\(.*\)"$/\1/p' Cargo.toml | head -1)
IFS=. read -r major minor patch <<< "$version"
apk=$out/mk8-redux-android-$version.apk

# --- the programs ---
nice make -s -j"$JOBS" ARCH=android GAME=written PGO=0
nice scripts/build-makeshaders.sh android
nice cargo build -q --release --locked --target aarch64-linux-android -j "$JOBS"
rm -rf $w/apk; mkdir -p $w/apk/lib/arm64-v8a $w/apk/assets/engine $w/apk/assets/licenses $w/apk/classes
lib=$w/apk/lib/arm64-v8a engine=$w/apk/assets/engine
strip() { "$NDK_BIN/llvm-strip" --strip-all -o "$2" "$1"; }
strip build/android-written/mk8 $lib/libmk8.so
strip build/android-written/libstart.so $lib/libstart.so
strip build/makeshaders-android $lib/libmakeshaders.so
strip $w/target/aarch64-linux-android/release/mk8-redux $lib/libmk8-redux.so

# --- what the app unpacks beside the game ---
cp assets/shaders.list $engine/spirv.list
cp assets/fonts/menu.font assets/fonts/font.ttf $engine/
# goes by it which of the game's files have to be made anew after an update
sum() { echo "$(sha256sum < "$1" | cut -c1-64)  $2"; }
{ sum $lib/libmakeshaders.so makeshaders; sum $lib/libmk8-redux.so mk8-redux; sum $engine/spirv.list spirv.list; } > $engine/engine.sha256

cp LICENSE NOTICE CREDITS.md LICENSES/* assets/fonts/OFL-font.ttf.txt assets/fonts/OFL-menu.font.txt driver/licenses/pocket-native-MIT.txt $w/apk/assets/licenses/
{ echo "== glslang 15.1.0 =="; cat build/glslang/src/LICENSE.txt; echo; echo "== SPIRV-Tools =="; cat build/spirv-tools/src/LICENSE
  echo; echo "== libc++ and compiler-rt, from the Android NDK =="; cat "$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/NOTICE"; } > $w/apk/assets/licenses/makeshaders.txt

# --- the package ---
sed -e "s|@VERSION_CODE@|$((major * 1000000 + minor * 1000 + patch))|" -e "s|@VERSION@|$version|" $app/AndroidManifest.xml > $w/AndroidManifest.xml
"$BUILD_TOOLS_BIN/aapt2" compile --dir $app/res -o $w/res.zip
"$BUILD_TOOLS_BIN/aapt2" link -o $w/new.apk --manifest $w/AndroidManifest.xml -I "$ANDROID_JAR" -A $w/apk/assets $w/res.zip
javac -encoding UTF-8 -nowarn --release 11 -classpath "$ANDROID_JAR" -d $w/apk/classes $app/java/io/github/mk8redux/*.java
"$BUILD_TOOLS_BIN/d8" --min-api 30 --lib "$ANDROID_JAR" --output $w/apk $w/apk/classes/io/github/mk8redux/*.class
(cd $w/apk && zip -q ../new.apk classes.dex && zip -q -r -9 ../new.apk lib)
"$BUILD_TOOLS_BIN/zipalign" -f 4 $w/new.apk $w/aligned.apk
[ -f "$key" ] || keytool -genkeypair -keystore "$key" -storepass "$KEYSTORE_PASS" -keypass "$KEYSTORE_PASS" -alias mk8redux -keyalg RSA -keysize 4096 -validity 10000 -dname "CN=MK8 Redux" > /dev/null 2>&1
"$BUILD_TOOLS_BIN/apksigner" sign --ks "$key" --ks-pass env:KEYSTORE_PASS --out "$apk" $w/aligned.apk
rm -f "$apk.idsig" $w/new.apk $w/aligned.apk
ls -l "$apk"

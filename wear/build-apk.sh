#!/bin/bash
# Manual APK build for the Outpost Wear OS app — same pipeline as the
# phone (Gradle daemon is broken in this env):
# kotlinc -> d8 -> aapt2 link -> zipalign -> apksigner.
# Signed with the PHONE app's keystore so watch and phone share a
# signature identity.
set -e
ROOT=~/workspace/OUTPOST/wear
TOOLS=~/workspace/android-tools
BT=$TOOLS/sdk/build-tools/34.0.0
AJAR=$TOOLS/sdk/platforms/android-34/android.jar
STDLIB=$TOOLS/lib/kotlin-stdlib.jar
if [ ! -f "$STDLIB" ]; then STDLIB=$TOOLS/kotlinc/lib/kotlin-stdlib.jar; fi
SRC=$ROOT/app/src/main/java/com/offgridtactix/outpost/watch
MAN=$ROOT/app/src/main/AndroidManifest.xml
OUT=$ROOT/build/manual
KS=~/workspace/OUTPOST/android/build/manual/debug.keystore
export JAVA_HOME=$TOOLS/jdk-17
export PATH=$JAVA_HOME/bin:$PATH
export JAVA_OPTS="-Xmx1536M -Xms256M"

rm -rf $OUT/classes $OUT/dex $OUT/app-base.apk $OUT/app-unsigned.apk $OUT/app-aligned.apk
mkdir -p $OUT/classes $OUT/dex

echo "== kotlinc =="
$TOOLS/kotlinc/bin/kotlinc -cp "$AJAR" -d $OUT/classes $(find $SRC -name '*.kt' | sort)

echo "== jar classes =="
$JAVA_HOME/bin/jar cf $OUT/classes.jar -C $OUT/classes .

echo "== d8 =="
$BT/d8 --lib "$AJAR" --min-api 30 --output $OUT/dex $OUT/classes.jar "$STDLIB"

echo "== aapt2 compile res =="
$BT/aapt2 compile --dir $ROOT/app/src/main/res -o $OUT/res.zip

echo "== aapt2 link =="
$BT/aapt2 link -o $OUT/app-base.apk -I "$AJAR" --manifest "$MAN" \
  --min-sdk-version 30 --target-sdk-version 34 \
  $OUT/res.zip

echo "== add dex =="
cp $OUT/app-base.apk $OUT/app-unsigned.apk
(cd $OUT/dex && zip -j ../app-unsigned.apk classes.dex > /dev/null)

echo "== zipalign =="
$BT/zipalign -f 4 $OUT/app-unsigned.apk $OUT/app-aligned.apk

echo "== apksigner =="
$BT/apksigner sign --ks $KS --ks-pass pass:android \
  --ks-key-alias overland --key-pass pass:android \
  --out $OUT/app-debug.apk $OUT/app-aligned.apk

cp $OUT/app-debug.apk ~/workspace/OUTPOST/outpost.watch.0.2.0.apk

echo "== verify =="
$BT/apksigner verify ~/workspace/OUTPOST/outpost.watch.0.2.0.apk
$BT/aapt2 dump badging ~/workspace/OUTPOST/outpost.watch.0.2.0.apk | head -4
echo BUILD_OK

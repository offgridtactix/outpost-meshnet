#!/bin/bash
# Manual APK build (Gradle daemon is broken in this env).
# kotlinc -> d8 -> aapt2 link -> zipalign -> apksigner
set -e
ROOT=~/workspace/OUTPOST/android
TOOLS=~/workspace/android-tools
BT=$TOOLS/sdk/build-tools/34.0.0
AJAR=$TOOLS/sdk/platforms/android-34/android.jar
STDLIB=$TOOLS/lib/kotlin-stdlib.jar
if [ ! -f "$STDLIB" ]; then STDLIB=$TOOLS/kotlinc/lib/kotlin-stdlib.jar; fi
SRC=$ROOT/app/src/main/java/com/offgridtactix/outpost
MAN=$ROOT/app/src/main/AndroidManifest.xml
OUT=$ROOT/build/manual
export JAVA_HOME=$TOOLS/jdk-17
export PATH=$JAVA_HOME/bin:$PATH

rm -rf $OUT/classes $OUT/dex $OUT/assets $OUT/app-base.apk $OUT/app-unsigned.apk $OUT/app-aligned.apk
mkdir -p $OUT/classes $OUT/dex $OUT/assets

echo "== bundle manual (assets/manual.md, copied fresh from docs/MANUAL.md) =="
cp $ROOT/../docs/MANUAL.md $OUT/assets/manual.md

echo "== javac: vendored LuaJ (org.luaj.vm2, pure-JVM sources in-tree) =="
rm -rf $OUT/luaj-classes $OUT/luaj.jar
mkdir -p $OUT/luaj-classes
$JAVA_HOME/bin/javac -source 8 -target 8 -nowarn -encoding UTF-8 \
  -d $OUT/luaj-classes $(find $ROOT/app/src/main/java/org -name '*.java' | sort)
$JAVA_HOME/bin/jar cf $OUT/luaj.jar -C $OUT/luaj-classes .

echo "== kotlinc =="
$TOOLS/kotlinc/bin/kotlinc -J-Xmx2300m -J-Xss128m -cp "$AJAR:$OUT/luaj.jar" -d $OUT/classes $(find $SRC -name '*.kt' | sort)

echo "== jar classes =="
$JAVA_HOME/bin/jar cf $OUT/classes.jar -C $OUT/classes .

echo "== d8 =="
$BT/d8 --lib "$AJAR" --min-api 26 --output $OUT/dex $OUT/classes.jar $OUT/luaj.jar "$STDLIB"

echo "== aapt2 compile res =="
$BT/aapt2 compile --dir $ROOT/app/src/main/res -o $OUT/res.zip

echo "== aapt2 link =="
$BT/aapt2 link -o $OUT/app-base.apk -I "$AJAR" --manifest "$MAN" \
  --min-sdk-version 26 --target-sdk-version 34 \
  -A $OUT/assets \
  $OUT/res.zip

echo "== add dex =="
cp $OUT/app-base.apk $OUT/app-unsigned.apk
(cd $OUT/dex && zip -j ../app-unsigned.apk classes.dex > /dev/null)

echo "== zipalign =="
$BT/zipalign -f 4 $OUT/app-unsigned.apk $OUT/app-aligned.apk

echo "== apksigner =="
$BT/apksigner sign --ks $OUT/debug.keystore --ks-pass pass:android \
  --ks-key-alias overland --key-pass pass:android \
  --out $OUT/app-debug.apk $OUT/app-aligned.apk

cp $OUT/app-debug.apk ~/workspace/OUTPOST/app-debug.apk

echo "== verify =="
$BT/apksigner verify ~/workspace/OUTPOST/app-debug.apk
$BT/aapt2 dump badging ~/workspace/OUTPOST/app-debug.apk | head -3
echo BUILD_OK

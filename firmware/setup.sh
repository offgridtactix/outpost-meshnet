#!/usr/bin/env bash
# Outpost firmware setup — drops the OverlandModule into a Meshtastic
# firmware checkout and builds for your hardware.
#
# Usage: ./setup.sh [firmware-version]   (default: master)
# Then:  cd meshtastic-firmware && pio run -e t-deck-tft
set -euo pipefail

VERSION="${1:-master}"
HERE="$(cd "$(dirname "$0")" && pwd)"

if [ ! -d "$HERE/meshtastic-firmware" ]; then
  echo "Cloning meshtastic/firmware @ $VERSION (shallow)…"
  git clone --depth 1 --branch "$VERSION" https://github.com/meshtastic/firmware.git \
    "$HERE/meshtastic-firmware"
fi

echo "Installing OverlandModule…"
cp "$HERE/src/OverlandModule.h" "$HERE/meshtastic-firmware/src/modules/"
cp "$HERE/src/OverlandModule.cpp" "$HERE/meshtastic-firmware/src/modules/"
cp "$HERE/src/OutpostPrefs.h" "$HERE/meshtastic-firmware/src/modules/"
cp "$HERE/src/OverlandAlmanac.h" "$HERE/meshtastic-firmware/src/modules/"
cp "$HERE/src/OutpostFieldGuide.h" "$HERE/meshtastic-firmware/src/modules/"
cp "$HERE/src/graphics/OutpostUI.h" "$HERE/meshtastic-firmware/src/graphics/"
cp "$HERE/src/graphics/OutpostUI.cpp" "$HERE/meshtastic-firmware/src/graphics/"
# Takeover hooks (outpostHomePoll/outpostSosPoll): the canonical file lives
# in patches/indicator/ (historical home of the Indicator build gates) and
# replaces the checkout's tftSetup.cpp wholesale — a fresh clone used to
# lose the hooks entirely because nothing synced this file.
cp "$HERE/patches/indicator/tftSetup.cpp" "$HERE/meshtastic-firmware/src/graphics/tftSetup.cpp"

echo "Installing Expansions platform (Lua runtime + store)…"
cp "$HERE/src/modules/Expansions.h" "$HERE/src/modules/Expansions.cpp" "$HERE/meshtastic-firmware/src/modules/"
cp "$HERE/src/modules/OutpostRfFeed.h" "$HERE/src/modules/OutpostRfFeed.cpp" "$HERE/src/modules/ExpansionsCA.h" "$HERE/meshtastic-firmware/src/modules/"
mkdir -p "$HERE/meshtastic-firmware/src/lua"
cp "$HERE/src/lua/"*.h "$HERE/src/lua/"*.hpp "$HERE/src/lua/"*.c "$HERE/meshtastic-firmware/src/lua/"

echo "Installing Outpost build assets (device-ui patcher + logos)…"
cp "$HERE/bin/outpost-deviceui-patch.py" "$HERE/meshtastic-firmware/bin/"
cp "$HERE/bin/outpost-boot-logo.c" "$HERE/bin/outpost-header-logo.c" "$HERE/bin/outpost-boot-arc-in.c" "$HERE/bin/outpost-boot-arc-out.c" "$HERE/bin/outpost-boot-topo.c" "$HERE/meshtastic-firmware/bin/"

echo "Applying Outpost source patches…"
apply_outpost_patch() {
  # $1 = patch file, $2 = checkout-relative target, $3 = marker proving applied
  local target="$HERE/meshtastic-firmware/$2"
  if grep -q "$3" "$target"; then
    echo "  already applied: $(basename "$1")"
  else
    patch --batch -p1 -d "$HERE/meshtastic-firmware" < "$1"
    grep -q "$3" "$target" || { echo "ERROR: patch did not take: $1" >&2; exit 1; }
    echo "  applied: $(basename "$1")"
  fi
}
# PacketAPI bluetooth latch removal (deck BT trap — see patches/packetapi-no-bt-latch.patch)
apply_outpost_patch "$HERE/patches/packetapi-no-bt-latch.patch" "src/mesh/api/PacketAPI.cpp" "packetapi-no-bt-latch"
# Router TX tap for the Expansions RF feed (rf.stats / tx airtime)
apply_outpost_patch "$HERE/patches/router-tx-feed.patch" "src/mesh/Router.cpp" "outpost-rf-feed"
# DIAG917 encode bisection markers (0.9.17 deck-send freeze hunt)
apply_outpost_patch "$HERE/patches/router-diag917.patch" "src/mesh/Router.cpp" "diag917-enc"
# Band Scan radio primitives for the OverlandModule sweep (0.9.10)
apply_outpost_patch "$HERE/patches/band-scan-radio.patch" "src/mesh/RadioLibInterface.h" "outpost-band-scan"
# DeviceMetadata "-outpost.<ver>" stamp + firmware_version field widening (0.9.6)
apply_outpost_patch "$HERE/patches/metadata-outpost-stamp.patch" "src/main.cpp" "outpost-metadata-stamp"
# T-Deck trackball GPIOs as light-sleep wake sources (0.9.23, batch item 12)
apply_outpost_patch "$HERE/patches/sleep-tdeck-trackball-wake.patch" "src/sleep.cpp" "outpost-tb-wake"
# OGT per-product hardware-model override hook (OUTPOST_HW_MODEL, e.g. 241 = OGT Sentinel)
apply_outpost_patch "$HERE/patches/hw-model-override-nrf52.patch" "src/platform/nrf52/architecture.h" "outpost-hw-model"
apply_outpost_patch "$HERE/patches/hw-model-override-esp32.patch" "src/platform/esp32/architecture.h" "outpost-hw-model"
# False-charging guard for the voltage-only VBUS fallback (0.9.28)
apply_outpost_patch "$HERE/patches/power-false-charging-guard.patch" "src/Power.cpp" "voltageOnlyVbusIn"

# T-Deck battery ADC calibration (0.9.30 — see patches/tdeck-adc-calibration.patch)
apply_outpost_patch "$HERE/patches/tdeck-adc-calibration.patch" "variants/esp32s3/t-deck/variant.h" "outpost-adc-cal"
# LovyanGFX bounded SPI/DMA register waits (0.9.29 GSOD fix). Targets the
# .pio libdeps copies, which exist only after the first pio fetch — when a
# copy is present and unpatched, apply its patch; marker-checked per env.
for env in t-deck-tft seeed-sensecap-indicator-tft; do
  case "$env" in
    t-deck-tft) p="$HERE/patches/lgfx-bounded-spi-wait-tdeck.patch" ;;
    *) p="$HERE/patches/lgfx-bounded-spi-wait-indicator.patch" ;;
  esac
  f="$HERE/meshtastic-firmware/.pio/libdeps/$env/LovyanGFX/src/lgfx/v1/platforms/esp32/Bus_SPI.cpp"
  if [ -f "$f" ]; then
    if grep -q "outpostBoundedRegWait" "$f"; then
      echo "  already applied: $(basename "$p") ($env)"
    else
      patch --batch -p1 -d "$HERE/meshtastic-firmware" < "$p"
      grep -q "outpostBoundedRegWait" "$f" || { echo "ERROR: patch did not take: $p" >&2; exit 1; }
      echo "  applied: $(basename "$p") ($env)"
    fi
  fi
done

# LGFX black init fill (0.9.31): the device-ui driver's first frame was
# a stock mint-green fillScreen (0x3DDA83) that flashed before the boot
# splash (field report, 2026-11-18). Same per-env libdeps mechanism as
# the bounded-wait patches above; marker-checked per env.
for env in t-deck-tft seeed-sensecap-indicator-tft; do
  case "$env" in
    t-deck-tft) p="$HERE/patches/lgfx-black-init-tdeck.patch" ;;
    *) p="$HERE/patches/lgfx-black-init-indicator.patch" ;;
  esac
  f="$HERE/meshtastic-firmware/.pio/libdeps/$env/meshtastic-device-ui/include/graphics/driver/LGFXDriver.h"
  if [ -f "$f" ]; then
    if grep -q "outpostBlackInit" "$f"; then
      echo "  already applied: $(basename "$p") ($env)"
    else
      patch --batch -p1 -d "$HERE/meshtastic-firmware" < "$p"
      grep -q "outpostBlackInit" "$f" || { echo "ERROR: patch did not take: $p" >&2; exit 1; }
      echo "  applied: $(basename "$p") ($env)"
    fi
  fi
done

echo "Checking profile separator discipline…"
python3 "$HERE/tools/check_separators.py"

echo "Installing Outpost hardware targets…"
for t in "$HERE"/targets/*; do
  [ -d "$t" ] || continue
  name="$(basename "$t")"
  case "$name" in
    tanmatsu) dest="$HERE/meshtastic-firmware/variants/esp32c6/tanmatsu" ;;
    t-deck) dest="$HERE/meshtastic-firmware/variants/esp32s3/t-deck" ;;
    seeed-solar-node) dest="$HERE/meshtastic-firmware/variants/nrf52840/seeed_solar_node" ;;
    heltec-t114) dest="$HERE/meshtastic-firmware/variants/nrf52840/heltec_mesh_node_t114" ;;
    rak4631) dest="$HERE/meshtastic-firmware/variants/nrf52840/rak4631" ;;
    seeed-sensecap-indicator) dest="$HERE/meshtastic-firmware/variants/esp32s3/seeed-sensecap-indicator" ;;
    tracker-t1000-e) dest="$HERE/meshtastic-firmware/variants/nrf52840/tracker-t1000-e" ;;
    mesh-tracker-x1) dest="$HERE/meshtastic-firmware/variants/nrf52840/seeed_mesh_tracker_X1" ;;
    *) echo "  (unknown target arch for $name — skipping)"; continue ;;
  esac
  mkdir -p "$dest"
  cp "$t/platformio.ini" "$dest/"
  [ -f "$t/variant.h" ] && cp "$t/variant.h" "$dest/"
  echo "  $name -> $dest"
done

if ! grep -q "OverlandModule" "$HERE/meshtastic-firmware/src/modules/Modules.cpp"; then
  echo "Registering module in Modules.cpp…"
  python3 - "$HERE/meshtastic-firmware/src/modules/Modules.cpp" <<'EOF'
import sys
p = sys.argv[1]
s = open(p).read()
s = s.replace('#include "modules/TextMessageModule.h"',
              '#include "modules/TextMessageModule.h"\n#include "modules/OverlandModule.h"')
# register inside setupModules(), next to the text message module
s = s.replace('textMessageModule = new TextMessageModule();',
              'textMessageModule = new TextMessageModule();\n    new OverlandModule();')
open(p, 'w').write(s)
EOF
fi

if ! grep -q "Expansions::registerModule" "$HERE/meshtastic-firmware/src/modules/Modules.cpp"; then
  echo "Registering Expansions feed module in Modules.cpp…"
  python3 - "$HERE/meshtastic-firmware/src/modules/Modules.cpp" <<'EOF'
import sys
p = sys.argv[1]
s = open(p).read()
s = s.replace('#include "modules/OverlandModule.h"',
              '#include "modules/OverlandModule.h"\n#include "modules/Expansions.h"')
s = s.replace('new OverlandModule();',
              'new OverlandModule();\n#if defined(ARCH_ESP32)\n    Expansions::registerModule();\n#endif')
open(p, 'w').write(s)
EOF
fi

echo "Done. Build with, e.g.:"
echo "  cd meshtastic-firmware && pio run -e t-deck-tft    # LilyGo T-Deck / T-Deck Plus (Outpost UI)"
echo "  cd meshtastic-firmware && pio run -e tanmatsu-c6  # Tanmatsu (ESP32-C6 radio, headless)"
echo "Flash with: pio run -e <env> -t upload"

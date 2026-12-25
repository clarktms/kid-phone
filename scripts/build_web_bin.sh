#!/usr/bin/env bash
# Build browser-installer images for ESP Web Tools.
#
# Usage:
#   scripts/build_web_bin.sh            # merge the existing .pio build artifacts
#   scripts/build_web_bin.sh --build    # run `pio run` first, then merge
#   scripts/build_web_bin.sh --version 0.4.0   # override the manifest version
#   scripts/build_web_bin.sh --out-dir docs/firmware
#       Write the GitHub Pages installer set:
#         kid_phone_full.bin, kid_phone_app.bin, ota_data_initial.bin (if the
#         partition table has otadata), manifest-install.json, manifest-update.json
#
# Default output (no --out-dir): web/firmware/kid_phone.bin (flashed at offset 0)
# and the version field of web/manifest.json updated in place.
#
# Offsets are not hardcoded where the build decides them: the bootloader and
# partition table offsets come from the generated sdkconfig, and the app (and
# otadata, if present) offsets come from partitions.csv.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

# A published image must not carry WiFi or SIP credentials. secrets.h is a
# developer override that gets compiled in, so refuse unless explicitly local.
if [[ -f "$ROOT/src/secrets.h" && " $* " != *" --allow-secrets "* ]]; then
  echo "error: src/secrets.h exists and would be baked into the image." >&2
  echo "Move it aside and rebuild, or pass --allow-secrets for a local-only test image." >&2
  exit 1
fi
ENV_NAME="esp32s3"
BUILD_DIR="$ROOT/.pio/build/$ENV_NAME"
SDKCONFIG="$ROOT/sdkconfig.$ENV_NAME"
PARTITIONS_CSV="$ROOT/partitions.csv"
APP_CONFIG="$ROOT/src/app_config.h"
OUT_DIR="$ROOT/web/firmware"
PAGES_LAYOUT=0
MANIFEST="$ROOT/web/manifest.json"

find_pio() {
  if [ -n "${PIO:-}" ]; then
    printf '%s\n' "$PIO"
  elif [ -x "$HOME/.platformio/penv/bin/pio" ]; then
    printf '%s\n' "$HOME/.platformio/penv/bin/pio"
  elif command -v pio >/dev/null 2>&1; then
    command -v pio
  else
    echo "pio not found (install PlatformIO, or set PIO=...)" >&2
    exit 1
  fi
}

find_python() {
  if [ -n "${PY:-}" ]; then
    printf '%s\n' "$PY"
  elif [ -x "$HOME/.platformio/penv/bin/python" ]; then
    printf '%s\n' "$HOME/.platformio/penv/bin/python"
  elif command -v python3 >/dev/null 2>&1; then
    command -v python3
  elif command -v python >/dev/null 2>&1; then
    command -v python
  else
    echo "python not found (set PY=...)" >&2
    exit 1
  fi
}

find_esptool() {
  local candidate
  if [ -n "${ESPTOOL:-}" ]; then
    printf '%s\n' "$ESPTOOL"
    return
  fi
  for candidate in \
    "$HOME/.platformio/packages/tool-esptoolpy/esptool.py" \
    "$HOME/.platformio/packages"/tool-esptoolpy@*/esptool.py \
    "$HOME/.platformio/packages/tool-esptool/esptool.py"
  do
    if [ -f "$candidate" ]; then
      printf '%s\n' "$candidate"
      return
    fi
  done
  echo "esptool not found under $HOME/.platformio/packages (set ESPTOOL=...)" >&2
  exit 1
}

DO_BUILD=0
VERSION=""
while [ $# -gt 0 ]; do
  case "$1" in
    --build) DO_BUILD=1 ;;
    --allow-secrets) ;;
    --version) VERSION="${2:?--version needs a value}"; shift ;;
    --out-dir)
      OUT_DIR="${2:?--out-dir needs a value}"
      case "$OUT_DIR" in
        /*) ;;
        *) OUT_DIR="$ROOT/$OUT_DIR" ;;
      esac
      PAGES_LAYOUT=1
      shift
      ;;
    -h|--help) sed -n '2,18p' "$0"; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
  shift
done

PY="$(find_python)"

if [ "$DO_BUILD" = 1 ]; then
  PIO="$(find_pio)"
  echo "== building with $PIO"
  (cd "$ROOT" && "$PIO" run -e "$ENV_NAME")
fi

ESPTOOL="$(find_esptool)"

for f in "$BUILD_DIR/bootloader.bin" "$BUILD_DIR/partitions.bin" "$BUILD_DIR/firmware.bin" "$SDKCONFIG" "$PARTITIONS_CSV" "$APP_CONFIG"; do
  [ -f "$f" ] || { echo "missing $f (run with --build, or build first)" >&2; exit 1; }
done
[ -f "$ESPTOOL" ] || { echo "esptool not found at $ESPTOOL (set ESPTOOL=...)" >&2; exit 1; }

# --- flash settings from the generated sdkconfig -------------------------
cfg() { sed -n "s/^$1=\"\{0,1\}\([^\"]*\)\"\{0,1\}$/\1/p" "$SDKCONFIG" | head -1; }
FLASH_MODE="$(cfg CONFIG_ESPTOOLPY_FLASHMODE)"
FLASH_FREQ="$(cfg CONFIG_ESPTOOLPY_FLASHFREQ)"
FLASH_SIZE="$(cfg CONFIG_ESPTOOLPY_FLASHSIZE)"
BOOT_OFF="$(cfg CONFIG_BOOTLOADER_OFFSET_IN_FLASH)"
PT_OFF="$(cfg CONFIG_PARTITION_TABLE_OFFSET)"
: "${FLASH_MODE:=dio}" "${FLASH_FREQ:=80m}" "${FLASH_SIZE:=16MB}" "${BOOT_OFF:=0x0}" "${PT_OFF:=0x8000}"

# --- offsets from partitions.csv -----------------------------------------
# Strip comments and spaces, then pick the first app partition (factory or
# ota_0, whichever comes first, which is what the bootloader boots on a
# fresh flash) and the otadata partition if there is one.
csv_rows() { sed -e 's/#.*//' -e 's/[[:space:]]//g' "$PARTITIONS_CSV" | awk -F, 'NF>=5 && $1!=""'; }
APP_OFF="$(csv_rows | awk -F, '$2=="app" {print $4; exit}')"
OTA_OFF="$(csv_rows | awk -F, '$2=="data" && $3=="ota" {print $4; exit}')"
NVS_OFF="$(csv_rows | awk -F, '$1=="nvs" {print $4; exit}')"
NVS_SIZE="$(csv_rows | awk -F, '$1=="nvs" {print $5; exit}')"
[ -n "$APP_OFF" ] || { echo "no app partition with an explicit offset in $PARTITIONS_CSV" >&2; exit 1; }

hex_to_int() {
  "$PY" -c 'import sys; print(int(sys.argv[1], 0))' "$1"
}

APP_OFF_INT="$(hex_to_int "$APP_OFF")"
OTA_OFF_INT=""
if [ -n "$OTA_OFF" ]; then
  OTA_OFF_INT="$(hex_to_int "$OTA_OFF")"
fi
NVS_OFF_INT=""
NVS_END_INT=""
if [ -n "$NVS_OFF" ] && [ -n "$NVS_SIZE" ]; then
  NVS_OFF_INT="$(hex_to_int "$NVS_OFF")"
  NVS_END_INT="$((NVS_OFF_INT + $(hex_to_int "$NVS_SIZE")))"
fi

PARTS=("$BOOT_OFF" "$BUILD_DIR/bootloader.bin" "$PT_OFF" "$BUILD_DIR/partitions.bin")
OTA_BIN=""
if [ -n "$OTA_OFF" ]; then
  OTA_BIN="$BUILD_DIR/ota_data_initial.bin"
  [ -f "$OTA_BIN" ] || { echo "partitions.csv has otadata but $OTA_BIN is missing" >&2; exit 1; }
  PARTS+=("$OTA_OFF" "$OTA_BIN")
fi
PARTS+=("$APP_OFF" "$BUILD_DIR/firmware.bin")

echo "== flash: mode $FLASH_MODE, freq $FLASH_FREQ, size $FLASH_SIZE"
echo "== bootloader $BOOT_OFF, partition table $PT_OFF, otadata ${OTA_OFF:-none}, app $APP_OFF"
if [ -n "$NVS_OFF" ]; then
  echo "== nvs $NVS_OFF size $NVS_SIZE (kept by the update manifest)"
fi

mkdir -p "$OUT_DIR"

if [ "$PAGES_LAYOUT" = 1 ]; then
  OUT_BIN="$OUT_DIR/kid_phone_full.bin"
else
  OUT_BIN="$OUT_DIR/kid_phone.bin"
fi

"$PY" "$ESPTOOL" --chip esp32s3 merge_bin -o "$OUT_BIN" \
  --flash_mode "$FLASH_MODE" --flash_freq "$FLASH_FREQ" --flash_size "$FLASH_SIZE" \
  "${PARTS[@]}"

if [ "$PAGES_LAYOUT" = 1 ]; then
  cp "$BUILD_DIR/firmware.bin" "$OUT_DIR/kid_phone_app.bin"
  if [ -n "$OTA_BIN" ]; then
    cp "$OTA_BIN" "$OUT_DIR/ota_data_initial.bin"
  fi
fi

# --- version into the manifest -------------------------------------------
if [ -z "$VERSION" ]; then
  VERSION="$(sed -n 's/^#define[[:space:]]\{1,\}APP_VERSION[[:space:]]\{1,\}"\([^"]*\)".*/\1/p' "$APP_CONFIG" | head -1)"
  [ -n "$VERSION" ] || { echo "APP_VERSION was not found in $APP_CONFIG" >&2; exit 1; }
fi

write_pages_manifests() {
  "$PY" - "$OUT_DIR" "$VERSION" "$APP_OFF_INT" "${OTA_OFF_INT:-}" "${NVS_OFF_INT:-}" "${NVS_END_INT:-}" <<'PYEOF'
import json, os, sys

out_dir, version, app_off, ota_off, nvs_off, nvs_end = sys.argv[1:7]
app_off = int(app_off)
ota_off = int(ota_off) if ota_off else None
nvs_off = int(nvs_off) if nvs_off else None
nvs_end = int(nvs_end) if nvs_end else None

def dump(name, payload):
    path = os.path.join(out_dir, name)
    with open(path, "w") as f:
        json.dump(payload, f, indent=2)
        f.write("\n")

install = {
    "name": "Kid Phone",
    "version": version,
    "new_install_prompt_erase": True,
    "new_install_improv_wait_time": 20,
    "builds": [
        {
            "chipFamily": "ESP32-S3",
            "parts": [
                {"path": "kid_phone_full.bin", "offset": 0}
            ],
        }
    ],
}

update_parts = [{"path": "kid_phone_app.bin", "offset": app_off}]
if ota_off is not None:
    update_parts.append({"path": "ota_data_initial.bin", "offset": ota_off})

# The update image must never write the NVS partition that holds Wi-Fi,
# Twilio, and button settings.
if nvs_off is not None and nvs_end is not None:
    for part in update_parts:
        start = part["offset"]
        path = os.path.join(out_dir, part["path"])
        size = os.path.getsize(path)
        end = start + size
        if start < nvs_end and end > nvs_off:
            raise SystemExit(
                f"update part {part['path']} at {start}..{end} overlaps nvs {nvs_off}..{nvs_end}"
            )

update = {
    "name": "Kid Phone",
    "version": version,
    "new_install_prompt_erase": False,
    "new_install_improv_wait_time": 20,
    "builds": [
        {
            "chipFamily": "ESP32-S3",
            "parts": update_parts,
        }
    ],
}

dump("manifest-install.json", install)
dump("manifest-update.json", update)
print(f"== wrote {os.path.join(out_dir, 'manifest-install.json')}")
print(f"== wrote {os.path.join(out_dir, 'manifest-update.json')}")
print(f"   version {version}")
print(f"   install offset 0 -> kid_phone_full.bin")
print(f"   update app offset {app_off} -> kid_phone_app.bin")
if ota_off is not None:
    print(f"   update otadata offset {ota_off} -> ota_data_initial.bin")
if nvs_off is not None:
    print(f"   nvs {nvs_off}..{nvs_end} is not written by manifest-update.json")
PYEOF
}

if [ "$PAGES_LAYOUT" = 1 ]; then
  write_pages_manifests
elif [ -f "$MANIFEST" ]; then
  "$PY" - "$MANIFEST" "$VERSION" <<'PYEOF'
import json, sys
path, version = sys.argv[1], sys.argv[2]
with open(path) as f:
    m = json.load(f)
m["version"] = version
with open(path, "w") as f:
    json.dump(m, f, indent=2)
    f.write("\n")
PYEOF
fi

sha256_file() {
  if command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$1" | cut -d' ' -f1
  else
    sha256sum "$1" | cut -d' ' -f1
  fi
}

SIZE="$(wc -c < "$OUT_BIN" | tr -d ' ')"
SHA="$(sha256_file "$OUT_BIN")"
echo "== wrote $OUT_BIN"
echo "   size    $SIZE bytes"
echo "   sha256  $SHA"
if [ "$PAGES_LAYOUT" = 1 ]; then
  APP_SIZE="$(wc -c < "$OUT_DIR/kid_phone_app.bin" | tr -d ' ')"
  echo "== wrote $OUT_DIR/kid_phone_app.bin"
  echo "   size    $APP_SIZE bytes"
  echo "   sha256  $(sha256_file "$OUT_DIR/kid_phone_app.bin")"
  if [ -f "$OUT_DIR/ota_data_initial.bin" ]; then
    echo "== wrote $OUT_DIR/ota_data_initial.bin"
    echo "   size    $(wc -c < "$OUT_DIR/ota_data_initial.bin" | tr -d ' ') bytes"
  fi
  echo "   version $VERSION (manifest-install.json, manifest-update.json)"
else
  echo "   version $VERSION (web/manifest.json)"
fi
echo
echo "NOTE: the image contains whatever src/secrets.h held at build time."
echo "Build public images only with secrets.h emptied (WiFi via Improv)."

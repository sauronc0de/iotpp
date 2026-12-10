#!/usr/bin/env bash
set -euo pipefail

# Build an OTA release of the selected profile (IOTPP_PROFILE) and write
# manifest.json plus the image, ready to copy into the directory the HTTPS
# manifest URL points at (one directory per profile).
#   IOTPP_PROFILE=laundry run esp32 release 1.0.1 [output-dir]
# The CA certificate is remembered in the CMake cache; pass it once with
#   OTA_CA_CERT=/path/ca.crt run esp32 release 1.0.0

source "$(dirname "${BASH_SOURCE[0]}")/../.utilities/esp-idf.sh"

version="${1:-}"
if [[ ! "$version" =~ ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$ ]]; then
    echo "Usage: run esp32 release <major.minor.patch> [output-dir]" >&2
    exit 1
fi
out="${2:-$PROJECT_DIR/build/ota/$PROFILE}"
sdkconfig="$SDKCONFIG_FILE"

# A release without a manifest URL could never be updated over the air again.
if ! grep -q '^CONFIG_TASK_OTA=y' "$sdkconfig" || grep -q '^CONFIG_OTA_MANIFEST_URL=""' "$sdkconfig"; then
    echo "ERROR: enable the ota task and set CONFIG_OTA_MANIFEST_URL first (run esp32 menuconfig)" >&2
    exit 1
fi
# Each profile has its own OTA channel, so other device types never see this image.
if ! grep -q "^CONFIG_OTA_MANIFEST_URL=\"https://[^\"]*/$PROFILE/manifest.json\"" "$sdkconfig"; then
    echo "ERROR: CONFIG_OTA_MANIFEST_URL must end in /$PROFILE/manifest.json for profile $PROFILE" >&2
    exit 1
fi

args=(-D "FIRMWARE_RELEASE=$version")
[[ -n "${OTA_CA_CERT:-}" ]] && args+=(-D "OTA_CA_CERT=$OTA_CA_CERT")
run_idf "${args[@]}" build

image="$BUILD_DIR/sentinel.bin"
# The app descriptor version is at offset 0x30 of the first segment (0x20 header + 0x10).
built="$(dd if="$image" bs=1 skip=$((0x20 + 0x10)) count=32 status=none | tr -d '\0')"
if [[ "$built" != "$version" ]]; then
    echo "ERROR: built image reports version '$built', expected '$version'" >&2
    exit 1
fi

mkdir -p "$out"
name="sentinel-$version.bin"
cp "$image" "$out/$name"
sha="$(sha256sum "$out/$name" | cut -d' ' -f1)"
size="$(stat -c %s "$out/$name")"
chip="$(sed -n 's/^CONFIG_IDF_TARGET="\(.*\)"$/\1/p' "$sdkconfig")"
cat > "$out/manifest.json.tmp" <<EOF
{
  "schema": 1,
  "application": "sentinel",
  "device_profile": "$PROFILE",
  "chip": "$chip",
  "version": "$version",
  "image": "$name",
  "sha256": "$sha",
  "size": $size
}
EOF
mv "$out/manifest.json.tmp" "$out/manifest.json"
echo "Release $version: $out/manifest.json + $name ($size bytes, sha256 $sha)"

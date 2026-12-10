#!/usr/bin/env bash
set -euo pipefail

# Copy a release made by `run esp32 release` to the OTA server over SSH.
#   run ota publish user@host[:dir]          (dir default: workspace/iotpp/host/data/ota/www/sentinel)
# The image is copied before the manifest, so devices never see a manifest
# whose image is missing.

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
src="${OTA_RELEASE_DIR:-$ROOT_DIR/firmware/build/ota}"
target="${1:-}"
if [[ -z "$target" ]]; then
    echo "Usage: run ota publish user@host[:dir]" >&2
    exit 1
fi
[[ "$target" == *:* ]] || target+=":workspace/iotpp/host/data/ota/www/sentinel"
host="${target%%:*}"
remote="${target#*:}"

image="$(python3 -I -c 'import json, sys; print(json.load(open(sys.argv[1]))["image"])' "$src/manifest.json")"
ssh "$host" "mkdir -p '$remote'"
scp -q "$src/$image" "$host:$remote/$image"
scp -q "$src/manifest.json" "$host:$remote/manifest.json.tmp"
ssh "$host" "mv '$remote/manifest.json.tmp' '$remote/manifest.json'"
echo "Published $image to $host:$remote"

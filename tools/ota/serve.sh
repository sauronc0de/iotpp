#!/usr/bin/env bash
set -euo pipefail

# Serve host/data/ota/www over HTTPS for OTA updates (see run ota setup).
#   run ota serve [--port 8450] [--bind 0.0.0.0]
# Releases go in www/sentinel/: manifest.json + sentinel-<version>.bin.

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
dir="${OTA_DIR:-$ROOT_DIR/host/data/ota}"
if [[ ! -f "$dir/tls/server.crt" ]]; then
    echo "ERROR: no certificate in $dir/tls; run: run ota setup <server-ip>" >&2
    exit 1
fi
exec python3 -I "$(dirname "${BASH_SOURCE[0]}")/server.py" --root "$dir/www" \
    --cert "$dir/tls/server.crt" --key "$dir/tls/server.key" "$@"

#!/usr/bin/env bash
# Regenerate the hub's device avatars from assets/img/<device name>.png (needs Pillow).
#   run hub avatars
set -euo pipefail
exec python3 -I "$(dirname "${BASH_SOURCE[0]}")/avatars.py" "$@"

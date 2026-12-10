#!/usr/bin/env bash
# Regenerate the hub pictures from assets/img (devices) and assets/img/features (peripheral types). Needs Pillow.
#   run hub avatars
set -euo pipefail
exec python3 -I "$(dirname "${BASH_SOURCE[0]}")/avatars.py" "$@"

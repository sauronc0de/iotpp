#!/usr/bin/env bash

# Shared project settings for build, flash and monitor, independent of cwd.
# Each device type is a profile (firmware/config/profiles/<name>.defaults) with
# its own local sdkconfig, build directory and OTA channel. Select it with
# IOTPP_PROFILE (default power-meter): IOTPP_PROFILE=laundry run esp32 build
PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../firmware" && pwd)"
PROFILE="${IOTPP_PROFILE:-power-meter}"
PROFILE_DEFAULTS="$PROJECT_DIR/config/profiles/$PROFILE.defaults"
if [[ ! "$PROFILE" =~ ^[a-z][a-z0-9-]*$ || ! -f "$PROFILE_DEFAULTS" ]]; then
    echo "ERROR: unknown profile '$PROFILE'; available:" \
        $(basename -s .defaults "$PROJECT_DIR"/config/profiles/*.defaults) >&2
    exit 1
fi
BUILD_DIR="$PROJECT_DIR/build/$PROFILE"
SDKCONFIG_FILE="$PROJECT_DIR/config/build/$PROFILE/sdkconfig"

if ! command -v idf.py >/dev/null 2>&1; then
    if [[ ! -f "${IDF_PATH:-/opt/esp/idf}/export.sh" ]]; then
        echo "ERROR: ESP-IDF not found. Activate its export.sh first." >&2
        exit 1
    fi
    source "${IDF_PATH:-/opt/esp/idf}/export.sh" >/dev/null
fi

run_idf() {
    mkdir -p "$(dirname "$SDKCONFIG_FILE")"
    echo "Profile: $PROFILE" >&2
    idf.py -C "$PROJECT_DIR" -B "$BUILD_DIR" --preset target-sentinel \
        -D APP_NAME=sentinel -D IDF_TARGET=esp32 -D "DEVICE_PROFILE=$PROFILE" \
        -D "SDKCONFIG=$SDKCONFIG_FILE" \
        -D "SDKCONFIG_DEFAULTS=$PROJECT_DIR/config/sdkconfig.defaults;$PROFILE_DEFAULTS" "$@"
}

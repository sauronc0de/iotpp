# iotpp

`run` is the main project tool: `run <category> <command> [arguments...]` runs `tools/<category>/<command>.sh`, forwarding any arguments. Available in the devcontainer terminal.

```sh
run esp32 build   # Build firmware
run esp32 erase   # Erase all flash (asks for confirmation)
run esp32 flash   # Flash firmware
run esp32 release # Build an OTA release: image + manifest.json
run dex build     # Build the native Linux DEX client
run dex client    # Build incrementally and query Info, Status and Config
run hub demo      # Hub web UI + simulated ESP32s on http://localhost:8090
run hub start     # Hub for real devices (see host/hub/README.md)
run ota setup     # Create the OTA CA and HTTPS certificate (on the server)
run ota serve     # Serve OTA releases over HTTPS (on the server)
run ota publish   # Copy the last release to the OTA server over SSH
```

Default port: `/dev/ttyUSB0`. Override it with `ESPPORT=/dev/ttyUSB1 run esp32 flash`.
If flashing stops with a serial transfer error, try another USB cable first (a
poor cable also floods the boot log with `rst:ets` lines); `-b 115200` is a fallback.

## Device profiles

Each device type is a profile: `firmware/config/profiles/<name>.defaults` selects its
tasks on top of the shared `firmware/config/sdkconfig.defaults`. Every esp32 and
ota command works on the profile in `IOTPP_PROFILE` (default `power-meter`):

| Profile | Tasks | Device |
|---|---|---|
| `power-meter` | `server_dex`, `ota`, `monitor_rbamp` (Pikachu) | Consumption meter |
| `laundry` | `server_dex`, `ota`, `monitor_poliwhirl` (Poliwag, Poliwhirl) | Dryer and washer on/off |

```sh
IOTPP_PROFILE=laundry run esp32 menuconfig      # WiFi, monitoring host, OTA URL, pins
IOTPP_PROFILE=laundry run esp32 release 1.0.0   # firmware/build/ota/laundry
IOTPP_PROFILE=laundry run esp32 flash
```

A profile keeps its local `firmware/config/build/<profile>/sdkconfig` (WiFi credentials
included, never committed), its build directory `firmware/build/<profile>` and its
OTA channel: the manifest URL must end in `/<profile>/manifest.json`, and releases
carry the profile, so a device only installs firmware of its own type.

## Select device tasks

Run `run esp32 menuconfig` and open **Device tasks** to enable or disable tasks.
Save, then run `run esp32 build` and flash the resulting firmware. The selection
is stored in the profile's local `sdkconfig`; fresh configurations start from the
profile defaults.

The menu automatically discovers every `firmware/tasks/<name>/CMakeLists.txt`.
Adding a new task module makes its checkbox appear on the next configuration or
build, without editing a task registry or the menu. A task may also provide
`firmware/tasks/<name>/Kconfig`; its settings are automatically included when enabled.
Only selected tasks contribute sources and startup calls to the firmware.

## OTA updates — Mew (type 151)

Sentinel includes an independent OTA task: HTTPS checks every six hours,
automatic installation of compatible newer firmware, two OTA slots and boot
rollback. New firmware is confirmed only after a local observation window
(`CONFIG_OTA_BOOT_VALIDATION_SECONDS`) and a successful ICMP ping to
`CONFIG_OTA_VALIDATION_PING_HOST` (default `8.8.8.8`, empty pings the WiFi gateway)
within `CONFIG_OTA_NETWORK_VALIDATION_SECONDS`; otherwise the previous firmware is
restored and the rejected image is not installed again. Mew exposes both slots, versions, running/next-boot flags, progress,
persistent polling configuration and manual actions over DEX: `FirmwareCheck`
checks now, `FirmwareRetry` first forgets a rolled-back release so it can be installed
again. The status field `update` reports `Current`, `Outdated`, `Rejected` or `Unknown`
against the server's release (`candidate`); the hub colors it.

```sh
run esp32 menuconfig                            # Set OTA manifest URL
run esp32 release 1.0.1                         # Build + manifest.json in firmware/build/ota/<profile>
run dex client mew-status --id 2
run dex client mew-check --id 2
run dex client mew-retry --id 2                 # Retry a release that was rolled back
run dex client mew-config --id 2 --interval 0     # Manual-only checks
```

### OTA server and releases

The firmware downloads over HTTPS only, from the directory of
`CONFIG_OTA_MANIFEST_URL`, and trusts the CA embedded at build time
(`OTA_CA_CERT`). Releases live in `host/data/ota/www/sentinel/<profile>/` on the server.

One-time setup on the server (from its clone in `~/workspace/iotpp`):

```sh
run ota setup 192.168.1.106 my-server           # CA (kept) + server cert, in host/data/ota/tls
cp tools/ota/iotpp-ota.service ~/.config/systemd/user/
systemctl --user daemon-reload && systemctl --user enable --now iotpp-ota   # HTTPS on :8450
```

Then, on the build machine, copy `host/data/ota/tls/ca.crt` from the server and
flash once over USB with the manifest URL and the CA; later releases go over the air:

```sh
# CONFIG_OTA_MANIFEST_URL="https://192.168.1.106:8450/sentinel/<profile>/manifest.json"
OTA_CA_CERT=/path/to/ca.crt run esp32 release 1.0.0   # Remembered by the profile's build
run esp32 flash                                       # USB, only the first time
run esp32 release 1.0.1                               # Version must increase
run ota publish user@server                           # Image first, then manifest
run dex client mew-check --id 2                       # Or wait for the periodic check
```

`run esp32 release` refuses to build without a manifest URL, because that image
could never be updated over the air. Keep `host/data/ota/tls/ca.key` safe: it
reissues the server certificate (for example after an IP change, `run ota setup
<new-ip>`) without reflashing devices. The WiFi credentials and monitoring host are
compiled in, so every release must be built with the same local `sdkconfig`.

## Dryer and washer — Poliwag (type 60) and Poliwhirl (type 61)

`monitor_poliwhirl` reads one MPU-6050 (GY-521) per machine, each on its own I2C
controller and DEX peripheral instance:

| Machine | Type | Instance | I2C | SDA / SCL / INT |
|---|---|---|---|---|
| Dryer (on top) | Poliwag | #3 | 0 | 21 / 22 / 34 |
| Washer | Poliwhirl | #4 | 1 | 18 / 19 / 35 |

Both sensors are read through their hardware FIFO at 250 Hz. Every window
(`samplePeriodMs`, 1 s by default) becomes one sample: per-axis mean (with
gravity), RMS and peak of the accelerometer and the gyroscope, the vibration (RMS
of |acceleration|), the dominant frequency and its amplitude (Hann-windowed DFT
over the first 256 readings), the RMS of |acceleration| in four bands (0–10,
10–30, 30–60 and 60–125 Hz), the die temperature and the number of readings.
Samples are queued for 15 minutes and published every `publishPeriodMs` (1 s by
default), like Pikachu.

Each window is also one step of the machine's on/off detection (`machine`, also
in the status, and `level` in the sample). The level is a moving RMS of the
vibration (`detection.averageSeconds`); the machine turns On after the level stays
at or above `onLevel` for `onSeconds`, and Off after it stays below `offLevel` for
`offSeconds`. Each machine shows up in its own band, whichever sensor picks
it up: the dryer at 60–125 Hz (band 3: ~21 mg on its sensor), a washer spin at
10–30 Hz (band 1). The washer's wash phases do not show at all, and during a
spin the dryer stacked on top sways more than the washer (14 mg against 6 mg),
so:

- the dryer level is its sensor's band 3, which a spin does not reach (≤ 1.7 mg);
- the washer level is band 1 of both sensors together, minus the dryer's own
  share there: `crossTalk` ‰ of the dryer sensor's band 3 in its latest window
  (published as `crossTalk`, in mg).

Defaults, from the first cycles, all configurable from the hub:

| | onLevel | offLevel | averageSeconds | onSeconds | offSeconds | crossTalk |
|---|---|---|---|---|---|---|
| Poliwag (dryer) | 8 mg | 5 mg | 5 | 60 | 120 | — |
| Poliwhirl (washer) | 4 mg | 3 mg | 30 | 60 | 1200 | 400 ‰ |

The washer turns On at its first spin (in the first wash, 35 min after the
start) and Off 20 min after the last one: its spins came 12–16 min apart. A
washer sensor placed where the drum's turning shows would let it turn On
earlier. The dryer's short `averageSeconds` keeps its anti-crease phase Off:
after drying it turns the drum for ~11 s every 4 min until the door opens, too
short to reach `onSeconds`; while drying it pauses at most ~4 s.

A single reading more than 500 mg away from where gravity usually is for the
mounting is left out of its window: a corrupt reading, not vibration. A window
with more than 10 % of such readings, or whose readings do not look like accel +
gyro (gravity far from 1 g, a gyro mean over 20 °/s or any gyro reading over
100 °/s, a mean acceleration more than 100 mg from the usual one), is discarded
and the FIFO resynchronized: an interrupted I2C read would otherwise shift every
later reading. One such reading or window is enough to turn a machine On. When a sensor
does not answer, the log lists the I2C addresses found with the configured pins
and with SDA/SCL swapped.

## Sentinel DEX listener

The native Linux C++ client links `libs/dex` and prints decoded enums using
`magic_enum`.

```sh
run dex build
run dex client                                 # Same as all; builds first
run dex client info
run dex client status
run dex client config
run dex client all 192.168.41.252 --port 4444
run dex client monitor                          # Listen on 0.0.0.0:4444 until Ctrl+C
run dex client monitor 192.168.41.252 --port 4444 # Only accept publications from this device
run dex client monitor --port 5555               # Override the local listening port
```

`monitor` listens locally on all IPv4 interfaces. The optional host is the
device's address and filters incoming publications by sender IP; omitting it
accepts publications from any device. It continuously receives UDP publications and prints the sender,
peripheral instance, acquisition timestamp (Unix UTC seconds), and decoded
Snorlax door state or Pikachu electrical measurements. Invalid publications are
reported and listening continues. Configure **Monitoring receiver → Shared monitoring
receiver hostname or IPv4** (`CONFIG_MONITOR_HOST`, default `192.168.41.117`)
to the IP of the machine running the client, with the same UDP port. All monitoring
tasks share this destination host.
The listener must be reachable over UDP from the device.
The devcontainer publishes host UDP port `4444` to container UDP port `4444`.
Rebuild the devcontainer after changing this mapping; configure the ESP32 with
the host machine's LAN IP, not the container's private IP. A different listening
port also needs a matching Docker UDP port mapping.

The sentinel receives binary DEX requests on UDP port `4444` (configurable) and
replies to the sender's IP and port using the raw little-endian structs in `dex.hpp`.

Query the device from the devcontainer using Bash, `timeout`, `dd` and `od`:

```sh
run dex request                                 # Same as all
run dex request all                             # Info, Status, Config in sequence
run dex request info                            # Firmware version
run dex request status                          # State, errors and notifications
run dex request config                          # Read configuration
run dex request all 192.168.41.252 --port 4444    # Override the target
```

The default target is `192.168.41.252:4444`. Each query waits for a reply before
the next is sent, with a timeout of 5 seconds. `all` continues after a failed
query and exits with a nonzero status if any query fails. The current listener
returns `UnsupportedOperation` for Config. The device must be reachable over
UDP from the container.

| CMD | Request DATA | Successful response DATA |
|---|---|---|
| `Info` | None | `dex::device::InfoHeader` (firmware version, factory WiFi MAC, peripheral count) + typed peripheral entries |
| `Status` | None | `dex::StatusData` (ready, no errors or notifications) |
| `Reset` | None | None; replies OK before restarting |

Unexpected DATA returns `InvalidParameter`; unsupported commands return
`UnsupportedOperation`. Datagrams over 1200 bytes return `OutOfRange`; empty
datagrams are ignored. Every reply echoes CMD and includes RESULT.

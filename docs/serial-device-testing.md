# X4 Classic installation and test loop

Use the existing Python/PlatformIO environment from the repository root:

```sh
.venv/bin/python scripts/test_x4c_device.py
```

This command writes firmware to the connected device. It selects exactly one
Espressif USB device, checks access, builds `x4c-serial`, checks the application
header and `x4c` board tag, identifies the chip and memory, backs up all 16 MiB
of Flash, invokes the existing PlatformIO upload recipe, and captures 20 seconds
of serial output. Selection is restricted to the Classic's S3 with embedded
8 MiB PSRAM and 16 MiB Flash. Those checks cannot distinguish every possible
physical S3 board; connect the X4 Classic selected by its owner.

To inspect the plan without changing the device:

```sh
.venv/bin/python scripts/test_x4c_device.py --dry-run
```

To select a port and capture longer:

```sh
.venv/bin/python scripts/test_x4c_device.py --port /dev/ttyACM0 --capture-seconds 60
```

On Windows, use `.venv\Scripts\python.exe` and a port such as `COM4`.
`--pio` accepts an existing PlatformIO executable. The helper respects
`PLATFORMIO_CORE_DIR`; when unset, it uses this checkout's `.cache/platformio`
if that directory already exists. It locates esptool in the current Python or
the selected core's cached Python environment. It does not install packages.

For later iterations, after keeping a verified backup:

```sh
.venv/bin/python scripts/test_x4c_device.py --no-backup
```

Runs use incremental builds. The upload target rechecks the same build; it does
not use PlatformIO's `nobuild` mode because this repository's dependency patch
hooks need the normal library graph. Do not edit firmware sources or run another
board build during a test run. `--capture-seconds 0` skips waiting for serial
output; uploading still happens.

## Permissions and reconnecting

On Linux, inspect `ls -l /dev/ttyACM0` when access is denied. The helper does not
run sudo or change account/device permissions. For temporary access to that
one node, run the following in your own terminal, using the actual port:

```sh
sudo setfacl -m "u:$(id -un):rw" /dev/ttyACM0
```

That ACL can disappear when USB creates a new device node. A persistent setup
can use the distribution's serial-port group or a narrowly scoped udev rule;
follow the host's policy rather than running the whole build as root.

Some running applications stop exposing USB after reset. If the device vanishes,
there is no serial port for a permission command to fix. On this Classic profile,
the side previous-page key is GPIO0 (`freeink-sdk/docs/xteink-x4c-support.md`).
Keep USB connected, hold that key, press and release the device's RESET button,
then release the key. This follows Espressif's
[GPIO0 download-mode procedure](https://docs.espressif.com/projects/esptool/en/latest/esp32s3/advanced-topics/boot-mode-selection.html).
Use the actual RESET control, not a guessed navigation-button combination.

Backup uses the chip's ROM loader with explicit 16 MiB capacity. The RAM stub's
bulk-read path stalled on the first connected Classic even at a lower baud;
the ROM path completed a full 16 MiB backup in about 20 minutes on the first host.
Keep that verified backup and use `--no-backup` for later iterations when suitable.
Probe and backup deliberately stay in download mode so they do not start the
old application between steps. If a check fails, the device may remain in
download mode; fix the reported issue and retry, or release navigation keys and
reset normally. After a manual download-mode entry, a successful upload may also
need a physical reset before the application runs. The first connected unit
needed this step; its owner then confirmed CrossPoint appeared on screen.

## Recorded evidence

Each run writes an owner-only directory under `.artifacts/device-tests/` with:

- `result.json`: image SHA-256, selected USB identity, backup hash, completed
  phase, capture size and detected crash markers.
- `build.log`, `tools.log`, `probe.log`, `backup.log` and `upload.log` for the
  steps that ran.
- `flash-before.bin`: the complete pre-installation Flash, unless explicitly
  skipped. Keep the first known-good backup separately before cleaning artifacts.
- `boot.log`: serial bytes received after upload. USB can re-enumerate; capture
  follows its serial number. Early ROM messages can be missed.

The normal board upload writes its bootloader, partition table, OTA selection
metadata and application. It does not request whole-chip erasure or forced
security/chip overrides. The backup does not contain the SD card; back up the
card separately, including `/.crosspoint`. Flash backups and logs may contain
private configuration; they are ignored by Git and should not be published.

An upload success proves esptool completed its write verification. It does not
prove the screen, input, network or resource thresholds work. Zero captured bytes
is reported explicitly and does not count as a successful boot. Obvious
panic/assert/brownout markers make the helper fail even after a completed upload.
Capture errors are reported separately from upload success. In particular,
temporary Linux ACLs may need to be restored after a physical reset before
runtime logs can be collected.
Check the screen and controls, then use the full
[device qualification procedure](serial-validation.md#device-procedure).

The helper's refusal paths can be checked without hardware:

```sh
.venv/bin/python -m unittest discover -s test -p test_device_pipeline.py
```

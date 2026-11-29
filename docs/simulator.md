# X4 Classic desktop simulator

Use the desktop simulator for layout, menu navigation, EPUB rendering and offline
serial-reader UI work. It compiles the actual firmware sources as a native SDL2
application. It does not upload anything to a device.

## This workstation

The ignored `platformio.local.ini` defines `simulator_x4c_serial`. It uses a generated host-only copy of the
sibling `../crosspoint-simulator` checkout at
`74a116dd12a8101abeb198bdcf9c531b2c38bb43`, with the X4 Classic buttons-only
800 x 480 profile, UC8279 controller selection and 8 MiB mock PSRAM.
The setup requires this simulator revision and fails on a different pin so the
adapters can be reviewed. The sibling checkout and firmware SDK pin are unchanged.

Run from the firmware checkout:

```sh
./scripts/run_simulator.py
./scripts/run_simulator.py --build-only
./scripts/run_simulator.py --no-build
./scripts/run_simulator.py --no-build --headless --smoke
```

The launcher uses the existing `.venv/bin/pio` and `.cache/platformio` when
available. Compiler cache files stay in `.cache/simulator/ccache`. The smoke run
uses a temporary SD directory, saves `.artifacts/simulator/smoke-*/home.bmp`, and exits.
It does not change the normal simulated SD.

Normal runs store books, settings and caches in `fs_/`. Put EPUB files in
`fs_/books/`. Use `--sd /absolute/path` for a separate test SD. This is host data;
do not point it at a physical reader's mounted SD or copy private device tokens
into it. The launcher preserves simulator environment variables, so upstream
scripted input, screen-text logging and screenshots remain available.

To compare reader-font performance, build both revisions with the same font
engine flags, preserve each simulator binary, then run each separately:

```sh
.venv/bin/python scripts/benchmark_reader_fonts.py \
  --binary /path/to/program --output .artifacts/font-bench-before
```

The benchmark requires SourceHanHW.ttf and ArkPixelUI assets installed as described
in [pixel-ui.md](pixel-ui.md). It uses a temporary SD, a fixed Chinese EPUB and three
runs of first opening, cached reopening and switching from a bitmap family to
Source Han in Text Settings. It saves logs, screenshots, binary/font hashes and
timings in the new output directory. Compare matching screenshot hashes as well
as timing medians. Cold means no application layout cache; the OS file cache is
not flushed. The simulator enables the firmware's auto-hinting and CFF options.
Desktop timing measures relative host costs; it cannot predict SD latency, device
heap fragmentation or physical display time. Qualify those on the X4 Classic.

| Key | Action |
| --- | --- |
| Up / Down | Side page buttons |
| Left / Right | Front navigation buttons |
| Enter | Confirm |
| Escape | Back |
| P | Power |
| S | Sleep; a mapped key wakes the simulator |

X4 Classic has no touch input. Close the SDL window to quit.

The default portrait window now targets **480 x 800 physical pixels**, even on a
fractionally scaled desktop. At this workstation's 160% scale that is 300 x 500
desktop coordinates. The host display fits its window after HiDPI negotiation,
uses nearest-neighbor texture sampling and forces integer renderer scaling.
It waits for window pixels and software-renderer output to agree before fitting;
SDL2-compat can update those sizes at different times during DPI negotiation.
This consistency check requires SDL 2.26 or newer headers. Older headers retain
integer sampling but use the earlier fitting path; their DPI framing is not qualified.
`CROSSPOINT_SIM_WINDOW_SCALE=2` requests 960 x 1600 physical pixels; fractional
values round to the nearest positive integer. Constrained window managers may
leave unused borders rather than stretch the panel pixels. Rendering, input and
firmware geometry still use the original panel coordinates.

The launcher defaults to
SDL software rendering on Linux/Wayland; an explicit `SDL_RENDER_DRIVER` is
respected. Software rendering alone does not fix the first-frame scaling race.

The generated host display also presents its existing pixel buffer again after
window show, exposure, resize or display-change events, and after the drawable
size changes. `HalGPIO` still owns SDL event polling and `HalDisplay` still
presents on the main thread. No firmware redraw or new framebuffer is needed.
Firmware rendering and desktop-wide scale settings are unchanged.

## Host-only adapters

`platformio.local.ini` loads `scripts/simulator/compat.py`. The hook selects C17
for old C dependencies and supplies Arduino declarations to the GIF decoder.
The generated simulator copy adds the firmware file-write budget contract, including
move ownership and all write overloads. It reuses `lib/hal/FileWriteBudget.h`.
The include adapters provide missing ESP compatibility definitions and real
OpenSSL streaming SHA-256, so serial cache keys and artifact digests match the
device. They are guarded against firmware use.

The hook replaces only `src/serial/SerialTransport.cpp` in the serial simulator
build with `scripts/simulator/SerialTransport.cpp`. This adapter rejects network
startup and reports that MicroLink is unavailable. It never opens a socket or
pretends that a tailnet session succeeded. Firmware sources, serial cache logic,
activities and EPUB rendering remain the production implementations. The
vendored MicroLink implementation is not linked into the native program.

The serial shelf and settings are available. Cached serial chapters can be read
when valid test artifacts are present. Import, refresh, pairing and downloads
cannot be validated in this setup. They still require device testing; host
Tailscale support would need a separate explicit transport implementation.

## Recreating the local configuration

Start from the simulator checkout's `sample-platformio-linux-wsl.ini` and use its
local `simulator=symlink://.cache/simulator/library` dependency. Run
`python3 scripts/simulator/prepare.py` before PlatformIO resolves it. The launcher
does this automatically; the build hook then refreshes the copy idempotently. For a symlinked
checkout, change the crypto pre-script path to
`pre:../crosspoint-simulator/skip_device_content_protection.py`.
Add `pre:scripts/simulator/compat.py` before the other pre-scripts.

The `simulator_x4c_serial` environment extends the base simulator and adds:

```ini
-DSIMULATOR_DEVICE_X4_CLASSIC
-DSIMULATOR_DISPLAY_UC8279
-UFREEINK_DEVICE_X4
-DFREEINK_DEVICE_X4CLASSIC=1
-DBOARD_HAS_PSRAM
-DCROSSPOINT_SERIAL_READER=1
-Iscripts/simulator/include
-Ithird_party/microlink/src
```

Keep the sample's source exclusions and ignored embedded libraries. Do not add
MicroLink to `lib_deps`. On this workstation, ArduinoJson, QRCode, AnimatedGIF and
WebSockets reuse the existing `x4c-serial` dependency cache through local symlinks.
On a new workstation, retain their upstream sample dependency declarations.

Linux needs SDL2 and OpenSSL development files, a C/C++ compiler, curl and
PlatformIO's native platform. This Fedora workstation already had SDL2 runtime
and OpenSSL headers. The SDL2 development RPM was downloaded and extracted under
`.cache/simulator/sysroot` without system installation. Its local build flags
replace `sdl2-config` with:

```ini
-I.cache/simulator/sysroot/usr/include/SDL2
-D_REENTRANT
-l:libSDL2-2.0.so.0
```

On a machine with SDL2 development files installed normally, use the sample's
`!sdl2-config --cflags --libs` instead.

## Validation limits

Desktop heap metrics and mock PSRAM do not model ESP32 allocation pressure,
fragmentation, FreeRTOS stack use, SD latency or battery consumption. The selected
controller is metadata; the simulator does not model physical grayscale,
waveforms, ghosting, refresh latency or power sequencing. Use
`scripts/test_x4c_device.py` for relevant device checks after desktop iteration.

If a layout/cache format changes, use a new `--sd` directory for isolated checks,
or back up the normal simulated SD before removing its affected caches. Do not
wipe progress merely to work around stale layout data.

## Setup checks

The native `simulator_x4c_serial` build passed. Checks covered a fresh-SD Home
screenshot, navigation to the serial shelf and connection settings, and opening
a generated EPUB and its reader menu. Streaming SHA-256 matched the standard
empty and split-input `abc` vectors. The generated host HalFile rejected writes
past its limit, preserved the limit after moves, and allowed unrestricted writes
when the limit was cleared. Logs are in `.cache/simulator/`; screenshots are in
`.artifacts/simulator/`. These are desktop checks, not hardware qualification.

The initial Wayland tests used SDL readback screenshots. Those forced another
presentation and missed the cropped first frame visible on the desktop. They
are not evidence of correct compositor output.

After the window-event redraw fix, the actual Niri window was captured without
any simulator screenshot schedule or synthetic key input. The compositor image
matched the complete 768 x 1280 reference pixel for pixel. See
`.artifacts/simulator/compositor-redraw-first.png` and
`.cache/simulator/window-redraw-build.log`. For display changes, check the actual
desktop output as well as SDL readback, including startup and idle frames.

The later pixel-grid check is in `.artifacts/pixel-grid/`.
`composited-window.png` is cropped from the actual screen at 160% desktop scale.
It fills 480 x 800 pixels with no letterboxing and matches the headless panel
except for the compositor's decorated corners. The earlier `desktop.png` was a
window-only capture that missed letterboxing; it does not establish the final
desktop framing. The original linear texture filter introduced intermediate
colors and uneven physical pixel widths.

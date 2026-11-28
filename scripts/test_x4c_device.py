#!/usr/bin/env python3
"""Build, back up, install and capture logs from one X4 Classic."""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]
TARGET = "x4c-serial"
FLASH_BYTES = 16 * 1024 * 1024
SLOT_BYTES = 0x640000


class PipelineError(Exception):
    pass


def image_identity(path: Path) -> dict:
    data = path.read_bytes()
    if len(data) < 24 or data[0] != 0xE9:
        raise PipelineError("Not an ESP application image")
    if struct.unpack_from("<H", data, 12)[0] != 9:
        raise PipelineError("The application is not for ESP32-S3")
    tags = set(re.findall(rb"CROSSPOINT-BOARD-V1:([A-Za-z0-9_-]+);", data))
    if tags != {b"x4c"}:
        raise PipelineError("The application must have only the x4c board tag")
    if len(data) > SLOT_BYTES:
        raise PipelineError("The application exceeds the X4 Classic OTA slot")
    return {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest(), "board": "x4c"}


def check_probe(output: str) -> None:
    if not re.search(r"Chip type:\s+ESP32-S3(?:\s|$)", output):
        raise PipelineError("Connected chip is not ESP32-S3; nothing was flashed")
    if not re.search(r"Embedded PSRAM 8MB(?:\s|\()", output):
        raise PipelineError("Expected the Classic's embedded 8MB PSRAM; nothing was flashed")
    if not re.search(r"Detected flash size:\s+16MB\b", output):
        raise PipelineError("Expected 16MB Flash; nothing was flashed")


def select_port(ports, requested: str | None):
    if requested:
        matches = [p for p in ports if p.device == requested or os.path.realpath(p.device) == os.path.realpath(requested)]
    else:
        matches = [p for p in ports if p.vid == 0x303A]
    if len(matches) != 1:
        raise PipelineError("Connect one Espressif reader, or select it with --port")
    return matches[0]


def executable(directory: Path, name: str) -> Path:
    return directory / ("Scripts" if os.name == "nt" else "bin") / (name + (".exe" if os.name == "nt" else ""))


def find_pio(requested: str | None) -> str:
    candidates = [requested] if requested else [str(executable(ROOT / ".venv", "pio")), shutil.which("pio")]
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            return str(Path(candidate).resolve())
    raise PipelineError("PlatformIO not found; activate the existing environment or pass --pio")


def find_tool_python(core: Path) -> str:
    candidates = [sys.executable, str(executable(core / "penv", "python"))]
    for candidate in candidates:
        if Path(candidate).is_file():
            probe = subprocess.run([candidate, "-c", "import esptool, serial"], capture_output=True, timeout=15)
            if probe.returncode == 0:
                return candidate
    raise PipelineError("esptool/pyserial missing; complete this target's normal PlatformIO setup first")


def run_step(command: list[str], log: Path, environment: dict) -> str:
    print(f"{log.stem}: {log}", flush=True)
    with log.open("wb") as output:
        result = subprocess.run(command, cwd=ROOT, env=environment, stdout=output, stderr=subprocess.STDOUT)
    if result.returncode:
        raise PipelineError(f"{log.stem} failed ({result.returncode}); inspect {log}")
    return log.read_text(errors="replace")


def probe_command(python: str, port: str) -> list[str]:
    # Never start the old application between identification and backup.
    return [python, "-u", "-m", "esptool", "--chip", "auto", "--port", port, "--baud", "921600",
            "--before", "default-reset", "--after", "no-reset", "flash-id"]


def backup_command(python: str, port: str, destination: Path) -> list[str]:
    # This S3's RAM stub stalls on bulk reads; the ROM path was measured working.
    return [python, "-u", "-m", "esptool", "--chip", "esp32s3", "--port", port, "--baud", "921600",
            "--no-stub", "--before", "default-reset", "--after", "no-reset", "read-flash",
            "--flash-size", "16MB", "--no-progress", "0", hex(FLASH_BYTES), str(destination)]


def capture_boot(port_info, duration: float, log: Path) -> dict:
    import serial
    from serial.tools import list_ports

    deadline = time.monotonic() + duration
    received = 0
    failure = None
    # Native USB can enumerate again with a different ACM number after flashing.
    while time.monotonic() < deadline:
        matches = [p for p in list_ports.comports() if p.serial_number == port_info.serial_number
                   and p.vid == port_info.vid and p.pid == port_info.pid] if port_info.serial_number else []
        candidate = matches[0].device if len(matches) == 1 else port_info.device
        try:
            with serial.Serial(port=None, baudrate=115200, timeout=0.2) as connection:
                connection.dtr = False
                connection.rts = False
                connection.port = candidate
                connection.open()
                connection.dtr = True  # Arduino CDC logging can require a connected host.
                with log.open("ab", buffering=0) as output:
                    while time.monotonic() < deadline:
                        chunk = connection.read(min(connection.in_waiting or 1, 4096))
                        output.write(chunk)
                        received += len(chunk)
                failure = None
                break
        except serial.SerialException as error:
            failure = str(error)
            time.sleep(0.25)
    text = log.read_text(errors="replace") if log.exists() else ""
    panic = any(marker in text for marker in ("Guru Meditation", "assert failed:", "panic'ed", "Brownout detector"))
    return {"bytes": received, "panic_seen": panic, "serial_error": failure,
            "note": "Capture starts after upload; early ROM output may be absent. UI and resource qualification are manual."}


def parser() -> argparse.ArgumentParser:
    result = argparse.ArgumentParser(description=__doc__)
    result.add_argument("--port", help="Serial port or /dev/serial/by-id path; otherwise require one Espressif device")
    result.add_argument("--pio", help="Existing PlatformIO executable")
    result.add_argument("--no-backup", action="store_true", help="Explicitly skip the default full 16MB Flash backup")
    result.add_argument("--capture-seconds", type=float, default=20, help="Post-upload serial capture duration (default: 20)")
    result.add_argument("--dry-run", action="store_true", help="Print the plan without building, probing, resetting or flashing")
    return result


def main(argv=None) -> int:
    args = parser().parse_args(argv)
    if not 0 <= args.capture_seconds <= 3600:
        parser().error("--capture-seconds must be between 0 and 3600")
    if args.dry_run:
        print(f"Target: {TARGET}; port: {args.port or 'one Espressif device'}")
        print("Incremental build; validate x4c image; probe S3/8MB PSRAM/16MB Flash")
        print(f"Full Flash backup: {not args.no_backup}; standard PlatformIO upload; capture: {args.capture_seconds:g}s")
        return 0

    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ") + "-" + uuid.uuid4().hex[:6]
    output = ROOT / ".artifacts" / "device-tests" / stamp
    output.mkdir(parents=True, mode=0o700)
    report = {"target": TARGET, "status": "started", "ui_verified": False}
    print(f"Run directory: {output}", flush=True)
    try:
        import serial  # noqa: F401
        from serial.tools import list_ports

        port = select_port(list_ports.comports(), args.port)
        # Opening with inactive modem lines checks Linux permissions before a build.
        with serial.Serial(port=None) as connection:
            connection.dtr = False
            connection.rts = False
            connection.port = port.device
            connection.open()
        report["device"] = {"port": port.device, "serial": port.serial_number, "vid": port.vid, "pid": port.pid}
        environment = dict(os.environ)
        local_core = ROOT / ".cache" / "platformio"
        if "PLATFORMIO_CORE_DIR" not in environment and local_core.is_dir():
            environment["PLATFORMIO_CORE_DIR"] = str(local_core)
        pio = find_pio(args.pio)
        run_step([pio, "run", "-e", TARGET], output / "build.log", environment)
        image = ROOT / ".pio" / "build" / TARGET / "firmware.bin"
        report["image"] = image_identity(image)
        print(f"Image: {report['image']['sha256']}", flush=True)
        info = json.loads(run_step([pio, "system", "info", "--json-output"], output / "tools.log", environment))
        tool_python = find_tool_python(Path(info["core_dir"]["value"]))
        probe = run_step(probe_command(tool_python, port.device), output / "probe.log", environment)
        check_probe(probe)
        report["status"] = "identified"
        if not args.no_backup:
            backup = output / "flash-before.bin"
            run_step(backup_command(tool_python, port.device, backup), output / "backup.log", environment)
            if backup.stat().st_size != FLASH_BYTES:
                raise PipelineError("Incomplete Flash backup; nothing was flashed")
            report["backup"] = {"path": str(backup), "sha256": hashlib.sha256(backup.read_bytes()).hexdigest()}
        if image_identity(image) != report["image"]:
            raise PipelineError("Image changed during preparation; nothing was flashed")
        # Reuse the board's existing upload recipe, including its boot metadata.
        report["status"] = "uploading"
        run_step([pio, "run", "-e", TARGET, "-t", "upload", "--upload-port", port.device],
                 output / "upload.log", environment)
        if image_identity(image) != report["image"]:
            raise PipelineError("Upload completed, but its image changed after validation; inspect the build logs")
        report["status"] = "flashed"
        report["capture"] = capture_boot(port, args.capture_seconds, output / "boot.log")
        if report["capture"]["panic_seen"]:
            raise PipelineError("Upload completed, but boot log contains a crash/brownout marker")
        print("Upload verified by esptool. Check the screen and controls on the reader.", flush=True)
        if report["capture"].get("serial_error"):
            print(f"Serial capture incomplete: {report['capture']['serial_error']}", flush=True)
        if not report["capture"]["bytes"]:
            print("No boot bytes captured; this is not proof of a successful boot.", flush=True)
        return 0
    except (PipelineError, OSError, ValueError, ImportError, subprocess.SubprocessError) as error:
        report["error"] = str(error)
        print(f"Stopped: {error}", file=sys.stderr)
        return 1
    finally:
        (output / "result.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    raise SystemExit(main())

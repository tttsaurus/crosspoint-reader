"""Exercise flash refusal paths without opening a device or invoking a flasher."""

import importlib.util
import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import MagicMock, patch

SPEC = importlib.util.spec_from_file_location("device_pipeline", Path(__file__).parents[1] / "scripts/test_x4c_device.py")
pipeline = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(pipeline)

PROBE = "Chip type: ESP32-S3 (QFN56)\nFeatures: Embedded PSRAM 8MB (AP_3v3)\nDetected flash size: 16MB\n"


def image(board="x4c", chip=9):
    data = bytearray(24)
    data[0] = 0xE9
    struct.pack_into("<H", data, 12, chip)
    return data + f"CROSSPOINT-BOARD-V1:{board};".encode()


class DevicePipelineTest(unittest.TestCase):
    def test_refuses_wrong_image_before_device_work(self):
        with TemporaryDirectory() as folder:
            path = Path(folder) / "firmware.bin"
            for payload in (image("x4pro"), image(chip=5), image() + b"CROSSPOINT-BOARD-V1:x4pro;", b"broken"):
                path.write_bytes(payload)
                with self.assertRaises(pipeline.PipelineError):
                    pipeline.image_identity(path)
            path.write_bytes(image())
            self.assertEqual(pipeline.image_identity(path)["board"], "x4c")

    def test_refuses_ambiguous_ports(self):
        ports = [SimpleNamespace(device=f"/dev/ttyACM{i}", vid=0x303A) for i in range(2)]
        with self.assertRaises(pipeline.PipelineError):
            pipeline.select_port(ports, None)
        self.assertIs(pipeline.select_port(ports, ports[1].device), ports[1])

    def test_refuses_wrong_memory_configuration(self):
        for changed in (PROBE.replace("16MB", "8MB"), PROBE.replace("PSRAM 8MB", "PSRAM 2MB")):
            with self.assertRaises(pipeline.PipelineError):
                pipeline.check_probe(changed)

    def run_pipeline(self, probe, backup_size):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        root = Path(folder.name)
        firmware = root / ".pio/build/x4c-serial/firmware.bin"
        firmware.parent.mkdir(parents=True)
        firmware.write_bytes(image())
        port = SimpleNamespace(device="/dev/fake-reader", vid=0x303A, pid=0x1001, serial_number="fixture")
        calls = []

        def run(command, log, environment):
            calls.append(command)
            if log.name == "tools.log":
                return json.dumps({"core_dir": {"value": str(root)}})
            if log.name == "probe.log":
                return probe
            if log.name == "backup.log":
                with Path(command[-1]).open("wb") as output:
                    output.truncate(backup_size)
            return ""

        with patch.object(pipeline, "ROOT", root), patch.object(pipeline, "find_pio", return_value="pio"), \
                patch.object(pipeline, "find_tool_python", return_value="python"), \
                patch.object(pipeline, "run_step", side_effect=run), \
                patch.object(pipeline, "capture_boot", return_value={"bytes": 0, "panic_seen": False}), \
                patch("serial.Serial", return_value=MagicMock()), \
                patch("serial.tools.list_ports.comports", return_value=[port]):
            result = pipeline.main([])
        report = json.loads(next(root.glob(".artifacts/device-tests/*/result.json")).read_text())
        return result, calls, report

    def test_wrong_chip_never_backs_up_or_uploads(self):
        result, calls, report = self.run_pipeline(PROBE.replace("ESP32-S3", "ESP32-C3"), 0)
        self.assertEqual(result, 1)
        self.assertFalse(any("read-flash" in cmd or "upload" in cmd for cmd in calls))
        self.assertNotEqual(report["status"], "flashed")

    def test_incomplete_backup_never_uploads(self):
        result, calls, report = self.run_pipeline(PROBE, 32)
        self.assertEqual(result, 1)
        self.assertFalse(any("upload" in cmd for cmd in calls))
        self.assertIn("Incomplete", report["error"])

    def test_backup_precedes_standard_upload_without_full_erase(self):
        result, calls, report = self.run_pipeline(PROBE, pipeline.FLASH_BYTES)
        self.assertEqual(result, 0)
        backup = next(i for i, cmd in enumerate(calls) if "read-flash" in cmd)
        upload = next(i for i, cmd in enumerate(calls) if "upload" in cmd)
        self.assertLess(backup, upload)
        self.assertIn("--no-stub", calls[backup])
        self.assertEqual(calls[backup][calls[backup].index("--flash-size") + 1], "16MB")
        self.assertEqual(calls[upload], ["pio", "run", "-e", "x4c-serial", "-t", "upload",
                                         "--upload-port", "/dev/fake-reader"])
        self.assertFalse(any("erase-flash" in cmd or "--force" in cmd for cmd in calls))
        self.assertEqual(report["status"], "flashed")
        self.assertFalse(report["ui_verified"])
        self.assertEqual(report["capture"]["bytes"], 0)

    def test_dry_run_has_no_subprocess_or_serial_side_effect(self):
        with patch.object(pipeline.subprocess, "run", side_effect=AssertionError("unexpected subprocess")):
            self.assertEqual(pipeline.main(["--dry-run"]), 0)


if __name__ == "__main__":
    unittest.main()

import json
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

EXE = Path(sys.argv[1]).resolve()
LIBRARY = Path(sys.argv[2]).resolve()
sys.argv = [sys.argv[0]]


def run_bridge(archive, out_dir, report_path):
    result = subprocess.run(
        [
            str(EXE),
            "extract",
            "--library",
            str(LIBRARY),
            "--archive",
            str(archive),
            "--out",
            str(out_dir),
            "--report",
            str(report_path),
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    return result


class BridgeTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)

    def extract(self, archive):
        out = self.base / (archive.name + ".out")
        report = self.base / (archive.name + ".json")
        result = run_bridge(archive, out, report)
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(report.read_text(encoding="utf-8")), out

    def test_protocol_handshake(self):
        result = subprocess.run(
            [
                str(EXE),
                "--protocol",
                "--library",
                str(LIBRARY),
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        protocol = json.loads(result.stdout)
        self.assertEqual(protocol["v"], 1)
        self.assertEqual(protocol["tool"], "7zbridge")
        self.assertEqual(protocol["report_v"], 1)
        self.assertTrue(protocol["library_version"])

    def test_zip_extracts_and_reports_sizes_and_crcs(self):
        archive = self.base / "sample.zip"
        with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as bundle:
            bundle.writestr("dir/a.txt", b"hello")
            bundle.writestr("b.txt", b"world")
        report, out = self.extract(archive)
        self.assertEqual(report["open"]["result"], "ok")
        self.assertEqual(report["archive_status"], "ok")
        self.assertEqual(len(report["entries"]), 2)
        self.assertEqual((out / "dir/a.txt").read_bytes(), b"hello")
        self.assertEqual((out / "b.txt").read_bytes(), b"world")
        for entry in report["entries"]:
            self.assertEqual(entry["op_result"], "ok")
            self.assertEqual(entry["written"], entry["declared_size"])
            self.assertEqual(entry["crc_actual"], entry["crc_expected"])

    def test_corrupt_zip_reports_crc_error(self):
        archive = self.base / "bad.zip"
        with zipfile.ZipFile(archive, "w", zipfile.ZIP_STORED) as bundle:
            bundle.writestr("a.txt", b"hello")
        data = bytearray(archive.read_bytes())
        data[data.index(b"hello")] ^= 0xFF
        archive.write_bytes(bytes(data))
        report, _out = self.extract(archive)
        self.assertEqual(report["archive_status"], "error")
        self.assertTrue(
            any(entry["op_result"] != "ok" for entry in report["entries"]),
            report,
        )

    def test_path_traversal_is_contained(self):
        archive = self.base / "traversal.zip"
        with zipfile.ZipFile(archive, "w") as bundle:
            bundle.writestr("../evil.txt", b"evil")
            bundle.writestr("sub/../../escape.txt", b"escape")
        report, out = self.extract(archive)
        self.assertFalse((self.base / "evil.txt").exists())
        self.assertFalse((self.base / "escape.txt").exists())
        for entry in report["entries"]:
            self.assertNotIn("..", entry["output"])
        extracted = {
            path.relative_to(out).as_posix()
            for path in out.rglob("*")
            if path.is_file()
        }
        self.assertEqual(extracted, {"evil.txt", "sub/escape.txt"})

    def test_sanitized_path_collision_is_an_error(self):
        archive = self.base / "collision.zip"
        with zipfile.ZipFile(archive, "w") as bundle:
            bundle.writestr("dir/./a.txt", b"first")
            bundle.writestr("dir/a.txt", b"second")
        report, _out = self.extract(archive)
        self.assertEqual(report["archive_status"], "error")
        self.assertEqual(
            [entry["write_ok"] for entry in report["entries"]], [True, False]
        )
        self.assertIn("collides", report["entries"][1]["reason"])


if __name__ == "__main__":
    unittest.main()

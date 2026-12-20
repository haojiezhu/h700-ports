import hashlib
import pathlib
import subprocess
import sys
import tempfile
import unittest


BINARY = sys.argv[1]
del sys.argv[1:]


class InspectTests(unittest.TestCase):
    def run_tool(self, *args):
        return subprocess.run([BINARY, *map(str, args)], text=True, capture_output=True, check=False)

    def test_read_only_modes_and_limits(self):
        with tempfile.TemporaryDirectory(prefix="galaxy-assets-cli-") as directory:
            root = pathlib.Path(directory)
            yaz0 = root / "literal.szs"
            yaz0.write_bytes(b"Yaz0\x00\x00\x00\x03" + b"\x00" * 8 + b"\xe0abc")
            table = root / "empty.bcsv"
            table.write_bytes(bytes.fromhex("00000000 00000000 00000010 00000000"))
            initial = {path.name: hashlib.sha256(path.read_bytes()).hexdigest() for path in root.iterdir()}
            for mode in ("inspect", "validate"):
                result = self.run_tool(mode, "yaz0", yaz0, 1024)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("3 decoded bytes", result.stdout)
                result = self.run_tool(mode, "auto", table, 16)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("0 rows, 0 fields", result.stdout)
            for args in (("validate", "yaz0", yaz0, 2),
                         ("validate", "bcsv", table, 15),
                         ("validate", "bcsv", table, "-1"),
                         ("validate", "bcsv", table, " -1"),
                         ("validate", "bcsv", root / "missing", 16),
                         ("extract", "bcsv", table, 16),
                         ("validate", "unknown", table, 16)):
                result = self.run_tool(*args)
                self.assertNotEqual(result.returncode, 0, args)
            self.assertEqual(initial, {path.name: hashlib.sha256(path.read_bytes()).hexdigest() for path in root.iterdir()})
            self.assertEqual(self.run_tool("inspect", "bcsv", table).returncode, 2)


if __name__ == "__main__":
    unittest.main()

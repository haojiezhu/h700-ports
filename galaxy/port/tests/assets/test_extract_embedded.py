import hashlib
import importlib.util
from pathlib import Path
import struct
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("extract_embedded", ROOT / "tools/extract_embedded_assets.py")
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


class EmbeddedTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.data = bytearray(0x140)
        struct.pack_into(">I", self.data, 0, 0x100)
        struct.pack_into(">I", self.data, 0x48, 0x80003100)
        struct.pack_into(">I", self.data, 0x90, 0x40)
        self.data[0x110:0x118] = b"resource"
        self.dol = self.root / "main.dol"
        self.dol.write_bytes(self.data)
        self.output = self.root / "output"
        self.expected = hashlib.sha1(self.data).hexdigest()
        self.symbols = {"asset.bin": (0x80003110, 8)}

    def extract(self):
        return module.extract(self.dol, self.output, self.expected, self.symbols)

    def test_exact_section_mapping_and_idempotence(self):
        result = self.extract()
        self.assertEqual((self.output / "asset.bin").read_bytes(), b"resource")
        self.assertEqual(result["asset.bin"]["bytes"], 8)
        before = (self.output / "asset.bin").stat().st_mtime_ns
        self.assertEqual(result, self.extract())
        self.assertEqual(before, (self.output / "asset.bin").stat().st_mtime_ns)
        self.assertEqual(self.dol.read_bytes(), self.data)

    def test_wrong_input_and_unmapped_symbol_create_nothing(self):
        self.expected = "0" * 40
        with self.assertRaisesRegex(ValueError, "does not match"):
            self.extract()
        self.assertFalse(self.output.exists())
        self.expected = hashlib.sha1(self.data).hexdigest()
        self.symbols["asset.bin"] = (0x8000313f, 2)
        with self.assertRaisesRegex(ValueError, "one DOL section"):
            self.extract()
        self.assertFalse(self.output.exists())

    def test_existing_conflict_is_preserved_before_any_writes(self):
        self.output.mkdir()
        (self.output / "asset.bin").write_bytes(b"user-data")
        self.symbols = {"new.bin": (0x80003110, 8), **self.symbols}
        with self.assertRaisesRegex(ValueError, "Refusing to replace"):
            self.extract()
        self.assertEqual((self.output / "asset.bin").read_bytes(), b"user-data")
        self.assertFalse((self.output / "new.bin").exists())

    def test_symlinks_rejected(self):
        self.output.mkdir()
        (self.root / "other").write_bytes(b"resource")
        (self.output / "asset.bin").symlink_to(self.root / "other")
        with self.assertRaisesRegex(ValueError, "Refusing to replace"):
            self.extract()
        self.assertEqual((self.root / "other").read_bytes(), b"resource")

    def test_section_validation(self):
        with self.assertRaisesRegex(ValueError, "Truncated"):
            module.section_spans(bytes(255))
        for offset, address, size in [(0xff, 0x80000000, 1), (0x100, 0xffffffff, 2), (0x100, 0, 65)]:
            changed = bytearray(self.data)
            for where, value in [(0, offset), (0x48, address), (0x90, size)]:
                struct.pack_into(">I", changed, where, value)
            with self.assertRaisesRegex(ValueError, "bounds"):
                module.section_spans(changed)
        changed = bytearray(self.data)
        for where, value in [(4, 0x120), (0x4c, 0x80003200), (0x94, 0x10)]:
            struct.pack_into(">I", changed, where, value)
        with self.assertRaisesRegex(ValueError, "Overlapping"):
            module.section_spans(changed)

    def test_pinned_source_contract(self):
        digest, symbols = module.pinned_contract()
        self.assertEqual(digest, "9a71008ae1ee9010e267fa67d1f0b0d4f0e895dd")
        self.assertEqual(symbols["ErrorMessageArchive.arc"], (0x8053dfe0, 0x9ac0))
        self.assertEqual(set(symbols), {output for _, output in module.ASSETS.values()})
        digest, european = module.pinned_contract("RMGP01")
        self.assertEqual(digest, "9bd1daa520bd1f573b6a4b82e03336e9c51b511f")
        self.assertEqual(european, symbols)

    def test_header_lists_every_disc(self):
        header = module.contract_header({region: module.pinned_contract(region) for region in module.REGIONS})
        self.assertIn('{"RMGE01", "9a71008ae1ee9010e267fa67d1f0b0d4f0e895dd", true, {', header)
        self.assertIn('{"RMGP01", "9bd1daa520bd1f573b6a4b82e03336e9c51b511f", false, {', header)
        self.assertEqual(header.count('{"ErrorMessageArchive.arc", 0x8053dfe0, 0x9ac0}'), 2)

    def test_unknown_dol_names_no_contract(self):
        with self.assertRaisesRegex(ValueError, "supported disc"):
            module.contract_for(self.dol)


if __name__ == "__main__":
    unittest.main()

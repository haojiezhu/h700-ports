import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("prepare_petari", ROOT / "tools/prepare_petari.py")
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


class PreparationTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.source = self.root / "upstream"
        self.source.mkdir()
        self.git("init", "--quiet", "-b", "master")
        self.original = "one\ntwo\nthree\nfour\nfive\n"
        (self.source / "source.txt").write_text(self.original)
        self.commit("fixture baseline")
        self.output = self.root / "generated"
        self.lock = self.root / "lock.json"
        self.pin()
        self.series = self.root / "series"
        self.series.write_text("")

    def git(self, *args):
        # An identity of its own: the machine may have none.
        return subprocess.run(["git", "-C", str(self.source), "-c", "user.name=Test",
                               "-c", "user.email=test@users.noreply.github.com", *args], check=True,
                              capture_output=True).stdout.decode()

    def commit(self, message):
        self.git("add", ".")
        self.git("commit", "--quiet", "-m", message)

    def pin(self):
        self.lock.write_text(json.dumps({"revision": self.git("rev-parse", "HEAD").strip()}))

    def prepare(self):
        module.prepare(self.source, self.output, self.lock, self.series)

    def patch(self):
        path = self.source / "source.txt"
        path.write_text(self.original.replace("three", "native"))
        (self.root / "native.patch").write_text(self.git("diff", "--full-index"))
        path.write_text(self.original)
        self.series.write_text("native.patch\n")

    def test_patch_update_and_rollback(self):
        first = self.lock.read_text()
        self.patch()
        self.prepare()
        self.assertIn("native", (self.output / "source.txt").read_text())
        self.assertEqual((self.source / "source.txt").read_text(), self.original)
        self.prepare()
        (self.source / "new.txt").write_text("upstream addition\n")
        self.commit("fixture upstream update")
        self.pin()
        self.prepare()
        self.assertTrue((self.output / "new.txt").exists())
        self.git("checkout", "--quiet", "--detach", json.loads(first)["revision"])
        self.lock.write_text(first)
        self.prepare()
        self.assertFalse((self.output / "new.txt").exists())
        self.assertIn("native", (self.output / "source.txt").read_text())

    def test_changed_patch_keeps_unchanged_source_timestamps(self):
        (self.source / "unchanged.txt").write_text("unchanged compilation input\n")
        self.commit("fixture independent translation unit")
        self.pin()
        self.prepare()
        previous = 1234567890000000000
        for name in ("source.txt", "unchanged.txt"):
            os.utime(self.output / name, ns=(previous, previous))
        self.patch()
        self.prepare()
        self.assertEqual((self.output / "unchanged.txt").stat().st_mtime_ns, previous)
        self.assertNotEqual((self.output / "source.txt").stat().st_mtime_ns, previous)
        self.assertIn("native", (self.output / "source.txt").read_text())
        self.assertEqual((self.source / "source.txt").read_text(), self.original)

    def test_execution_encoding_keeps_unicode_and_comments(self):
        source = '"日本" u"日本" U"日本" L"日本" u8"日本" /* "日本" */ // "日本"\n'
        converted = module.narrow_literal_bytes(source)
        expected = '"' + ''.join(chr(92) + f'{byte:03o}' for byte in bytes.fromhex('93fa967b')) + '"'
        self.assertEqual(converted, expected + source[len('"日本"'):])
        self.assertEqual(module.narrow_literal_bytes(converted), converted)
        self.assertEqual(module.narrow_literal_bytes('R"tag(日本)tag"'), expected)
        self.assertEqual(module.narrow_literal_bytes('u8R"tag(日本)tag"'), 'u8R"tag(日本)tag"')
        with self.assertRaises(UnicodeEncodeError):
            module.narrow_literal_bytes('"😀"')
        self.assertEqual(module.narrow_literal_bytes('u"😀" /* 😀 */'), 'u"😀" /* 😀 */')

    def test_generated_execution_bytes_compile(self):
        source_dir = self.source / 'src'
        source_dir.mkdir()
        source = r'''#include <cstdio>
int main() {
    const char* name = "チコガイドデモ終了" "a7";
    const char* escaped = "\"日本\\";
    const char* raw = R"tag(日本
\")tag";
    const char16_t* wide = u"日本";
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name); *p; ++p)
        std::printf("%02x", *p);
    return escaped[0] != '"' || escaped[5] != '\\' || raw[4] != '\n' || wide[0] != 0x65e5;
}
'''
        (source_dir / 'encoding.cpp').write_text(source)
        self.commit('fixture execution encoding')
        self.pin()
        self.prepare()
        generated = self.output / 'src/encoding.cpp'
        executable = self.root / 'encoding'
        subprocess.run(['c++', '-std=c++17', str(generated), '-o', str(executable)], check=True)
        result = subprocess.run([str(executable)], check=True, capture_output=True)
        self.assertEqual(result.stdout, b'83608352834b83438368836683828f4997b96137')
        self.assertEqual((source_dir / 'encoding.cpp').read_text(), source)

    def test_wrong_revision_and_dirty_upstream_rejected(self):
        self.lock.write_text(json.dumps({"revision": "0" * 40}))
        with self.assertRaisesRegex(ValueError, "does not match"):
            self.prepare()
        self.pin()
        (self.source / "source.txt").write_text("modified")
        with self.assertRaisesRegex(ValueError, "pristine"):
            self.prepare()
        self.assertFalse(self.output.exists())

    def test_failed_patch_preserves_previous_output(self):
        self.prepare()
        marker = (self.output / module.MARKER).read_bytes()
        self.patch()
        path = self.root / "native.patch"
        path.write_text(path.read_text().replace("-three", "-unmatched"))
        with self.assertRaises(subprocess.CalledProcessError):
            self.prepare()
        self.assertEqual((self.output / module.MARKER).read_bytes(), marker)
        self.assertEqual((self.output / "source.txt").read_text(), self.original)

    def test_user_edits_and_unmanaged_output_preserved(self):
        self.output.mkdir()
        (self.output / "keep.txt").write_text("keep")
        with self.assertRaisesRegex(ValueError, "unmanaged"):
            self.prepare()
        (self.output / "keep.txt").unlink()
        self.output.rmdir()
        self.prepare()
        (self.output / "source.txt").write_text("user change")
        with self.assertRaisesRegex(ValueError, "modified"):
            self.prepare()
        self.assertEqual((self.output / "source.txt").read_text(), "user change")

    def test_unsafe_paths_rejected(self):
        self.series.write_text("../outside.patch\n")
        with self.assertRaisesRegex(ValueError, "Invalid patch"):
            self.prepare()
        with self.assertRaisesRegex(ValueError, "separate"):
            module.prepare(self.source, self.source / "generated", self.lock, self.series)


if __name__ == "__main__":
    unittest.main()

from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
# Port layers that build only against the Wii SDK, JSystem and nw4r (README, "Source layout").
PLATFORM_LAYERS = ("assets", "compat", "graphics", "platform", "setup")
SOURCE_SUFFIXES = {".c", ".cpp", ".h", ".hpp", ".inc"}
# Galaxy's own code in Petari, and the port's game layer built on it.
GAME_INCLUDE = re.compile(r'^\s*#\s*include\s*[<"](Game|game)/', re.MULTILINE)


def game_includes(layer):
    found = []
    for path in sorted((ROOT / "src" / layer).rglob("*")):
        if path.suffix not in SOURCE_SUFFIXES:
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        for match in GAME_INCLUDE.finditer(text):
            line = text.count("\n", 0, match.start()) + 1
            found.append(f"{path.relative_to(ROOT)}:{line}")
    return found


class SourceLayerTests(unittest.TestCase):
    def test_platform_layers_do_not_include_game_code(self):
        for layer in PLATFORM_LAYERS:
            with self.subTest(layer=layer):
                self.assertEqual(game_includes(layer), [])

    def test_game_layer_holds_only_code_that_needs_game_classes(self):
        sources = sorted((ROOT / "src/game").glob("*.cpp"))
        self.assertTrue(sources)
        for path in sources:
            with self.subTest(path=path.name):
                text = path.read_text(encoding="utf-8")
                self.assertRegex(text, r'#\s*include\s*[<"]Game/', "uses no game class; move it to a platform layer")


if __name__ == "__main__":
    unittest.main()

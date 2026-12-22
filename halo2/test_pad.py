"""Run with python3 -B -m unittest discover -s halo2 from the repository root."""
import unittest

from check_pad import NAMES, verify
from cubexx_pad import EXPECTED_KEYS, NAME, translate


def sample(i=None):
    values = [0] * 13
    if i is not None:
        if i < 8:
            values[i + 1] = 255
        elif i < 16:
            values[0] = 1 << (i - 8)
        else:
            values[9 + (i - 16) // 2] = 32767 if i in (16, 19, 20, 23) else -32768
    return "pad " + " ".join(map(str, values))


def session():
    lines = ["Ready pad=18 state=24 feedback=70", sample()]
    for i in range(24):
        lines.extend([sample(i), sample()])
    return lines + ["Closed"]


class PadTest(unittest.TestCase):
    line = ("0" * 32 + "," + NAME +
            ",b:b3,a:b4,x:b5,y:b6,start:b10,back:b9,dpup:h0.1,"
            "rightstick:b15,righty:a3,lefttrigger:b13,platform:Linux,")

    def test_layout(self):
        result = translate(self.line, EXPECTED_KEYS)
        self.assertEqual(result, "0" * 32 + "," + NAME +
                         ",b:b0,a:b1,x:b2,y:b3,start:b7,back:b6,dpup:h0.1,"
                         "rightstick:b12,righty:a3,lefttrigger:b10,platform:Linux,")

    def test_unrecognized_device(self):
        for line, keys in [(self.line, EXPECTED_KEYS - {114}),
                           (self.line.replace(NAME, "Other"), EXPECTED_KEYS),
                           (self.line.replace("b:b3", "b:b1"), EXPECTED_KEYS)]:
            with self.assertRaises(ValueError):
                translate(line, keys)

    def test_repeated_samples(self):
        lines = session()
        lines[2:2] = [sample(0), sample(0), sample()]
        self.assertEqual(verify(lines), NAMES)

    def test_failures(self):
        full = session()
        for bad in [full[1:], full[:-1], full + full, full[:-2] + ["Closed"],
                    full[:3] + full[4:], full[:2] + full[4:],
                    full[:2] + [sample(1)] + full[3:],
                    [s.replace("32767", "21000") for s in full],
                    [s.replace("state=24", "state=32") for s in full]]:
            with self.assertRaises(ValueError):
                verify(bad)


if __name__ == "__main__":
    unittest.main()

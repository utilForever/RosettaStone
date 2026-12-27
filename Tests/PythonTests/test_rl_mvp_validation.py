# Copyright (c) 2026 Chris Ohk

import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


class MVPValidationTest(unittest.TestCase):
    def test_optimized_python_fails_before_starting_a_run(self):
        script = Path(__file__).resolve().parents[2] / "Scripts/validate_rl_mvp.py"
        for flags, optimize in ((["-O"], None), (["-OO"], None), ([], "1")):
            with (
                self.subTest(flags=flags, optimize=optimize),
                tempfile.TemporaryDirectory() as directory,
            ):
                output = Path(directory) / "run"
                environment = os.environ.copy()
                environment.pop("PYTHONOPTIMIZE", None)
                if optimize is not None:
                    environment["PYTHONOPTIMIZE"] = optimize
                # An existing executable satisfies argument validation without LibTorch.
                result = subprocess.run(
                    [sys.executable, *flags, str(script), sys.executable,
                     "--baseline", "--output", str(output)],
                    env=environment, capture_output=True, text=True, timeout=10,
                )
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("requires assertions", result.stderr)
                self.assertEqual(result.stdout, "")
                self.assertFalse(output.exists())


if __name__ == "__main__":
    unittest.main()

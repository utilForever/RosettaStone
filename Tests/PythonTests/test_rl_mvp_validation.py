# Copyright (c) 2026 Chris Ohk

import json
import os
import runpy
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "Scripts/validate_rl_mvp.py"


class MVPValidationTest(unittest.TestCase):
    def test_episode_checksum_covers_samples_and_provenance(self):
        read = runpy.run_path(str(SCRIPT))["episode_provenance"]
        sample = (ROOT / "Resources/SchemaGolden/v1/self-play.rssp").read_bytes()
        mage = {"id": "fixed_deck_mirror_v1", "fingerprint": "fnv1a64:062677ca83ef7642"}
        provenance = {
            "version": 1,
            "game_seed": 1084,
            "search_seed": 42,
            "start_player": 1,
            "sampling": None,
            "player1": mage,
            "player2": mage,
        }
        trailer = json.dumps(provenance, sort_keys=True, separators=(",", ":")).encode()
        # Fixed little-endian checksum verified with SelfPlayReplay.
        data = (
            struct.pack("<4sII", b"RSEP", 3, 1)
            + sample
            + trailer
            + bytes.fromhex("536b3998339f4f98")
        )
        self.assertEqual(read(data), provenance)
        for offset in (12 + 16, data.rindex(b"1084"), -1):
            with self.subTest(offset=offset):
                damaged = bytearray(data)
                damaged[offset] ^= 1
                with self.assertRaisesRegex(ValueError, "Invalid episode checksum"):
                    read(damaged)

    def test_optimized_python_fails_before_starting_a_run(self):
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
                    [
                        sys.executable,
                        *flags,
                        str(SCRIPT),
                        sys.executable,
                        "--baseline",
                        "--output",
                        str(output),
                    ],
                    env=environment,
                    capture_output=True,
                    text=True,
                    timeout=10,
                )
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("requires assertions", result.stderr)
                self.assertEqual(result.stdout, "")
                self.assertFalse(output.exists())


if __name__ == "__main__":
    unittest.main()

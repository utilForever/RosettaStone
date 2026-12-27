# Copyright (c) 2026 Chris Ohk

import json
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory


def main():
    cli = sys.argv[1]
    with TemporaryDirectory() as directory:
        root = Path(directory).resolve() / "arena 한글"
        root.mkdir()
        path = root / "arena.json"
        seeds = [
            {"game_seed": 1082, "search_seed": 42},
            {"game_seed": 1083, "search_seed": 43},
        ]
        config = {"seeds": seeds, "simulations": 2, "max_depth": 1}

        def run(settings):
            path.write_text(json.dumps(settings), encoding="utf-8")
            return subprocess.run(
                [cli, "arena", path],
                cwd=root,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
            )

        result = run(config)
        assert result.returncode == 0, result.stderr
        report = json.loads(result.stdout)
        assert report["format_version"] == 2
        assert report["fixture"] == "fixed_deck_mirror_v1"
        assert report["root_noise"] is False
        assert report["temperature"] == 0
        assert (report["wins"], report["draws"], report["losses"]) == (2, 0, 2)
        assert report["score"] == 0.5
        assert report["config"] == {
            **config,
            "candidate": None,
            "incumbent": None,
            "start_player": 1,
            "max_decisions": 512,
            "exploration": 1.0,
        }
        assert len(report["games"]) == 4
        mage = {"id": report["fixture"], "fingerprint": "fnv1a64:062677ca83ef7642"}
        for seed, pair in zip(
            seeds, (report["games"][:2], report["games"][2:]), strict=True
        ):
            assert [game["candidate_seat"] for game in pair] == [1, 2]
            assert [game["outcome"] for game in pair] == ["win", "loss"]
            assert pair[0]["decisions"] == pair[1]["decisions"] > 0
            for game in pair:
                assert game["game_seed"] == seed["game_seed"]
                assert game["search_seed"] == seed["search_seed"]
                assert game["provenance"] == {
                    **seed,
                    "version": 1,
                    "start_player": 1,
                    "sampling": None,
                    "player1": mage,
                    "player2": mage,
                }

        repeated = run(report["config"])
        assert repeated.returncode == 0, repeated.stderr
        assert json.loads(repeated.stdout) == report

        failures = [
            {"seeds": []},
            {"seeds": [{"game_seed": 1}]},
            {"seeds": [{"game_seed": 1, "search_seed": -1}]},
            {"seeds": [{"game_seed": 2**32, "search_seed": 0}]},
            {"seeds": [{**seeds[0], "extra": 1}]},
            {"simulations": 1},
            {"simulations": True},
            {"max_depth": 0},
            {"max_decisions": 1},
            {"exploration": -1},
            {"start_player": 3},
            {"temperature": 1},
            {"candidate": "missing.pt"},
        ]
        for change in failures:
            failed = run({**config, **change})
            assert failed.returncode > 0, failed.stdout
            assert failed.stderr, "A failed arena must explain the error"
            assert not failed.stdout.strip(), "Do not publish a partial score"
        assert list(root.iterdir()) == [path]


if __name__ == "__main__":
    main()

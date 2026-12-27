# Copyright (c) 2026 Chris Ohk

"""Exercise the fixed-deck MVP through the production training and promotion CLIs."""

import argparse
import json
import math
import struct
import subprocess
import sys
import time
from pathlib import Path
from tempfile import TemporaryDirectory


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")
    return path


def run(command):
    start = time.perf_counter()
    result = subprocess.run(
        command, check=True, stdout=subprocess.PIPE, text=True, encoding="utf-8"
    )
    return result.stdout, time.perf_counter() - start


def episode_provenance(data):
    magic, version, count = struct.unpack_from("<4sII", data)
    assert (magic, version) == (b"RSEP", 3) and count > 0
    checksum = 14695981039346656037
    for byte in memoryview(data)[:-8]:
        checksum = ((checksum ^ byte) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    if checksum != struct.unpack_from("<Q", data, -8)[0]:
        raise ValueError("Invalid episode checksum")
    return json.loads(data[12 + count * 26022 : -8])


def validate(cli, trainer, root, baseline):
    if not __debug__:
        raise SystemExit(
            "MVP validation requires assertions; remove -O/-OO and unset PYTHONOPTIMIZE"
        )
    root.mkdir(parents=True)  # Never reuse or overwrite a previous experiment.
    iteration = {
        "output_dir": "iteration",
        "episodes": 1,
        "replay_capacity": 4096,
        "batch_size": 4,
        "training_steps": 2,
        "game_seed": 1084,
        "search_seed": 42,
        "replay_seed": 1084,
        "training_seed": 1084,
        "simulations": 2,
        "max_depth": 1,
        "max_decisions": 512,
        "root_noise_fraction": 0,
        "temperature": 0,
    }
    arena = {
        "seeds": [
            {
                "game_seed": (20000 if baseline else 1082) + i,
                "search_seed": (30000 if baseline else 42) + i,
            }
            for i in range(100 if baseline else 2)
        ],
        "simulations": 32 if baseline else 2,
        "max_depth": 8 if baseline else 1,
        "max_decisions": 512,
        "exploration": 1.0,
        "start_player": 1,
    }
    iteration_path = write_json(root / "iteration.json", iteration)
    promotion_path = write_json(
        root / "promotion.json",
        {
            "candidate_manifest": "iteration/manifest.json",
            "best_model": "best.pt",
            "output_dir": "promotion",
            "threshold": 0.55,
            "arena": arena,
        },
    )

    command = (
        [cli, "iterate"]
        if trainer == "cpp"
        else [sys.executable, "-m", "rosetta_rl_iteration"]
    )
    print(f"Running {trainer} self-play, replay and training: {root}", flush=True)
    stdout, iteration_seconds = run([*command, str(iteration_path)])
    manifest_path = Path(stdout.strip())
    assert manifest_path == root / "iteration" / "manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    assert manifest["format_version"] == 2
    assert manifest["status"] == "candidate_ready"
    assert manifest["trainer"] == trainer
    assert manifest["schema_versions"] == {
        "artifact": 1,
        "model": 1,
        "observation": 1,
        "policy": 1,
        "sample": 1,
        "replay": 1,
        "episode": 3,
        "provenance": 1,
    }
    assert manifest["losses"]["step"] == iteration["training_steps"]
    assert all(
        math.isfinite(manifest["losses"][key]) for key in ("policy", "value", "total")
    )
    assert manifest["replay_size"] > 0
    assert len(manifest["episodes"]) == iteration["episodes"]
    assert len(manifest["batches"]) == iteration["training_steps"]
    mage = {"id": "fixed_deck_mirror_v1", "fingerprint": "fnv1a64:062677ca83ef7642"}
    mirror = {
        "version": 1,
        "start_player": 1,
        "player1": mage,
        "player2": mage,
        "sampling": None,
    }
    for index, (path, provenance) in enumerate(
        zip(manifest["episodes"], manifest["episode_provenance"], strict=True)
    ):
        assert (
            episode_provenance(Path(path).read_bytes())
            == provenance
            == {
                **mirror,
                "game_seed": iteration["game_seed"] + index,
                "search_seed": iteration["search_seed"] + index,
            }
        )
    for path in manifest["batches"]:
        assert struct.unpack_from("<4sII", Path(path).read_bytes()) == (
            b"RSBT",
            1,
            iteration["batch_size"],
        )
    assert not (root / "best.pt").exists()

    print(
        f"Running {len(arena['seeds']) * 2} paired-seat arena games and promotion",
        flush=True,
    )
    stdout, promotion_seconds = run([cli, "promote", str(promotion_path)])
    decision = json.loads(stdout)
    assert decision == json.loads(
        (root / "promotion" / "decision.json").read_text(encoding="utf-8")
    )
    assert decision["format_version"] == 1
    assert decision["schema_versions"] == manifest["schema_versions"]
    assert decision["training"] == manifest
    assert decision["incumbent"] == {"id": "uniform_policy_v1", "source": None}
    result = decision["arena"]
    assert result["format_version"] == 2
    assert result["fixture"] == "fixed_deck_mirror_v1"
    assert result["root_noise"] is False and result["temperature"] == 0
    assert result["config"] == {
        **arena,
        "candidate": (root / "promotion" / "candidate.pt").as_posix(),
        "incumbent": None,
    }
    games = result["games"]
    assert len(games) == len(arena["seeds"]) * 2
    for index, seed in enumerate(arena["seeds"]):
        for seat in (1, 2):
            game = games[2 * index + seat - 1]
            assert game["candidate_seat"] == seat
            assert all(game[key] == value for key, value in seed.items())
            assert game["provenance"] == {**mirror, **seed}
            assert 0 < game["decisions"] <= arena["max_decisions"]
    for outcome, key in (("win", "wins"), ("draw", "draws"), ("loss", "losses")):
        assert result[key] == sum(game["outcome"] == outcome for game in games)
    assert result["wins"] + result["draws"] + result["losses"] == len(games)
    assert result["score"] == (result["wins"] + 0.5 * result["draws"]) / len(games)
    accepted = result["score"] >= 0.55
    assert decision["decision"] == ("accepted" if accepted else "rejected")
    candidate = Path(manifest["candidate"]).read_bytes()
    assert (root / "promotion" / "candidate.pt").read_bytes() == candidate
    if accepted:
        assert (root / "best.pt").read_bytes() == candidate
    else:
        assert not (root / "best.pt").exists()
    assert not list(root.glob("*.pending"))
    assert not (root / "best.pt.promotion-lock").exists()

    summary = {
        "mode": "baseline" if baseline else "smoke",
        "trainer": trainer,
        "games": len(games),
        **{key: result[key] for key in ("wins", "draws", "losses", "score")},
        "decision": decision["decision"],
        "acceptance_passed": baseline and accepted,
        "seconds": {"iteration": iteration_seconds, "promotion": promotion_seconds},
        "runtime": decision["runtime"],
    }
    write_json(root / "validation.json", summary)
    print(json.dumps(summary, indent=2), flush=True)
    if baseline and not accepted:
        raise SystemExit("MVP acceptance failed: score below 0.55 over 200 games")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli", type=Path, help="Path to the built RosettaRL executable")
    parser.add_argument("--trainer", choices=("cpp", "python"), default="cpp")
    parser.add_argument(
        "--output", type=Path, help="New directory for retained artifacts"
    )
    parser.add_argument(
        "--baseline",
        action="store_true",
        help="Run the fixed 200-game acceptance suite instead of smoke",
    )
    args = parser.parse_args()
    cli = str(args.cli.resolve(strict=True))
    if args.baseline and args.output is None:
        parser.error("--baseline requires --output to preserve evaluation evidence")
    if args.output is not None:
        validate(cli, args.trainer, args.output.resolve(), args.baseline)
    else:
        with TemporaryDirectory() as directory:
            validate(cli, args.trainer, Path(directory).resolve() / "mvp", False)


if __name__ == "__main__":
    main()

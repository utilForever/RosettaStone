# Copyright (c) 2026 Chris Ohk

import json
import math
import os
import struct
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory


def main():
    cli = sys.argv[1]
    with TemporaryDirectory() as directory:
        root = Path(directory).resolve() / "iteration 한글 artifacts"
        root.mkdir()
        config_path = root / "run.json"
        config = {
            "output_dir": "first",
            "episodes": 2,
            "replay_capacity": 16,
            "batch_size": 4,
            "training_steps": 2,
            "simulations": 2,
            "max_depth": 1,
            "max_decisions": 512,
            "root_noise_fraction": 0,
            "temperature": 0,
            "game_seed": 1081,
            "search_seed": 42,
            "replay_seed": 1081,
            "training_seed": 1081,
        }
        config_path.write_text(json.dumps(config), encoding="utf-8")
        result = subprocess.run(
            [cli, "iterate", config_path],
            cwd=root,
            check=True,
            capture_output=True,
            text=True,
            encoding="utf-8",
        )

        manifest_path = root / "first" / "manifest.json"
        assert Path(result.stdout.strip()) == manifest_path
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        assert manifest["format_version"] == 2
        assert manifest["status"] == "candidate_ready"
        assert manifest["trainer"] == "cpp"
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
        assert manifest["losses"]["step"] == config["training_steps"]
        assert all(
            math.isfinite(manifest["losses"][key])
            for key in ("policy", "value", "total")
        )
        assert manifest["episode_seeds"] == [
            {"game_seed": 1081, "search_seed": 42},
            {"game_seed": 1082, "search_seed": 43},
        ]
        assert manifest["batch_seeds"] == [1081, 1082]
        assert len(manifest["episodes"]) == 2
        assert len(manifest["batches"]) == 2
        artifacts = [Path(manifest[key]) for key in ("initial_model", "candidate")]
        artifacts += [Path(path) for path in manifest["episodes"] + manifest["batches"]]
        assert all(path.is_file() for path in artifacts)
        assert not (root / "first.pending").exists()
        counts = []
        for path, provenance, seed in zip(
            manifest["episodes"],
            manifest["episode_provenance"],
            manifest["episode_seeds"],
            strict=True,
        ):
            data = Path(path).read_bytes()
            magic, version, rows = struct.unpack_from("<4sII", data)
            assert (magic, version) == (b"RSEP", 3) and rows > 0
            assert json.loads(data[12 + rows * 26022 : -8]) == provenance
            assert all(provenance[key] == value for key, value in seed.items())
            counts.append(rows)
        count = sum(counts)
        assert manifest["replay_size"] == config["replay_capacity"] < count
        compute = manifest["compute"]
        assert compute["environment_interactions"] == count
        assert compute["training_samples"] == 8
        assert 0 < compute["training_seconds"] <= compute["elapsed_seconds"] < math.inf
        for path in map(Path, manifest["batches"]):
            assert struct.unpack_from("<4sII", path.read_bytes()) == (b"RSBT", 1, 4)

        original = {path: path.read_bytes() for path in artifacts + [manifest_path]}
        # Older v2 checkpoints can recover interaction counts from their episodes.
        legacy = root / "legacy.json"
        legacy.write_text(
            json.dumps(
                {
                    k: v
                    for k, v in manifest.items()
                    if k not in ("compute", "weight_checksums")
                }
            ),
            encoding="utf-8",
        )
        comparison = {
            "candidate_manifest": legacy.name,
            "seeds": [{"game_seed": 1083, "search_seed": 44}],
            "simulations": 2,
            "max_depth": 1,
        }
        config_path.write_text(json.dumps(comparison), encoding="utf-8")
        report = json.loads(subprocess.check_output([cli, "compare", config_path]))
        assert len(report["comparisons"]) == 5
        assert report["agents"]["trained"]["compute"] == {
            **compute,
            "elapsed_seconds": None,
            "training_seconds": None,
        }
        assert all(path.read_bytes() == data for path, data in original.items())

        # A legacy manifest can still verify the cold start from its seed.
        initial = Path(manifest["initial_model"])
        initial.write_bytes(original[Path(manifest["candidate"])])
        result = subprocess.run([cli, "compare", config_path], capture_output=True)
        assert result.returncode > 0 and not result.stdout
        assert b"initial weights" in result.stderr
        initial.write_bytes(original[initial])

        # Every failure must preserve the published replay and current best.
        for change in ({"max_decisions": 1}, {"candidate_manifest": "missing.json"}):
            config_path.write_text(
                json.dumps({**comparison, **change}), encoding="utf-8"
            )
            result = subprocess.run([cli, "compare", config_path], capture_output=True)
            assert result.returncode > 0 and result.stderr and not result.stdout

        replay = manifest["episodes"]
        # Stop at the first arena decision if the recorded costs pass validation.
        recorded = root / "recorded.json"
        comparison["candidate_manifest"] = recorded.name
        comparison["max_decisions"] = 1
        config_path.write_text(json.dumps(comparison), encoding="utf-8")

        def check_interactions(
            value,
            limit=config["max_decisions"],
            error=b"interactions",
            *,
            capacity=config["replay_capacity"],
        ):
            run = {
                **manifest,
                "config": {
                    **manifest["config"],
                    "max_decisions": limit,
                    "replay_capacity": capacity,
                },
                "replay_size": min(count, capacity),
                "compute": {**compute, "environment_interactions": value},
            }
            recorded.write_text(json.dumps(run), encoding="utf-8")
            result = subprocess.run([cli, "compare", config_path], capture_output=True)
            assert result.returncode > 0 and not result.stdout
            assert error in result.stderr, result.stderr

        check_interactions(count + 1)
        archived = Path(replay[0]).rename(root / "archived.rsep")
        try:
            retained = counts[1]
            # Without imports or eviction the buffer still records the exact total.
            check_interactions(retained + 1, capacity=count + 1)
            check_interactions(count + 1, capacity=count + 1)
            check_interactions(
                count, capacity=count + 1, error=b"Arena game reached maxDecisions"
            )
            # A full buffer sets a lower bound even if one episode is archived.
            check_interactions(count - 1, capacity=count)
            check_interactions(retained)
            check_interactions(retained + config["max_decisions"] + 1)
            # RSEP counts are uint32 even when the decision limit is SIZE_MAX.
            max_size = 2 ** (struct.calcsize("P") * 8) - 1
            check_interactions(retained + 2**32, max_size)
            for valid in (retained + 1, retained + config["max_decisions"]):
                check_interactions(valid, error=b"Arena game reached maxDecisions")
            check_interactions(count, max_size, b"Arena game reached maxDecisions")
        finally:
            archived.rename(replay[0])

        best = manifest["candidate"]
        failed_configs = [
            config,  # Reusing an existing output directory is never a resume.
            {**config, "output_dir": "zero", "episodes": 0},
            {**config, "output_dir": "typo", "episode": 1},
            {
                **config,
                "output_dir": "truncated",
                "max_decisions": 1,
                "best_model": best,
                "replay_episodes": replay,
            },
        ]
        for failed in failed_configs:
            config_path.write_text(json.dumps(failed), encoding="utf-8")
            result = subprocess.run(
                [cli, "iterate", config_path],
                cwd=root,
                capture_output=True,
                text=True,
                errors="replace",
            )
            assert result.returncode > 0, result.stdout + result.stderr
            assert result.stderr, "A failed iteration must report its error"
            if failed["output_dir"] != "first":
                assert not (root / failed["output_dir"]).exists()
            assert not (root / (failed["output_dir"] + ".pending")).exists()
            assert all(path.read_bytes() == data for path, data in original.items())

        # An interrupted run's staging directory belongs to its original owner.
        pending = root / "occupied.pending"
        pending.mkdir()
        sentinel = pending / "keep.txt"
        sentinel.write_text("previous interrupted run", encoding="utf-8")
        config_path.write_text(
            json.dumps({**config, "output_dir": "occupied"}), encoding="utf-8"
        )
        result = subprocess.run(
            [cli, "iterate", config_path], cwd=root, capture_output=True
        )
        assert result.returncode > 0
        assert sentinel.read_text(encoding="utf-8") == "previous interrupted run"
        assert not (root / "occupied").exists()

        # Resolve the link before '..' for model, replay and new output paths.
        (root / "first" / "child").mkdir()
        try:
            (root / "link").symlink_to(
                root / "first" / "child", target_is_directory=True
            )
        except OSError as error:
            if os.name != "nt" or error.winerror not in (5, 50, 1314):
                raise
            print("Skipping symlink paths: Windows symlink creation is unavailable")
            return

        decoy = root / "initial.pt"
        decoy.write_bytes(b"wrong checkpoint from lexical path normalization")
        linked_config = {
            **config,
            "output_dir": "link/../new parent/linked",
            "best_model": "link/../initial.pt",
            "replay_episodes": ["link/../episode-0.rsep"],
            "episodes": 1,
            "training_steps": 1,
        }
        config_path.write_text(json.dumps(linked_config), encoding="utf-8")
        result = subprocess.run(
            [cli, "iterate", config_path],
            cwd=root,
            capture_output=True,
            text=True,
            encoding="utf-8",
        )
        assert result.returncode == 0, result.stdout + result.stderr
        linked_output = root / "first" / "new parent" / "linked"
        assert Path(result.stdout.strip()) == linked_output / "manifest.json"
        linked = json.loads(
            (linked_output / "manifest.json").read_text(encoding="utf-8")
        )
        assert linked["config"]["best_model"] == manifest["initial_model"]
        assert linked["episodes"][0] == manifest["episodes"][0]
        assert linked["episode_provenance"] == [manifest["episode_provenance"][0]] * 2
        assert Path(linked["episodes"][1]).read_bytes() == Path(replay[0]).read_bytes()
        assert Path(linked["candidate"]).is_file()
        assert not (root / "new parent").exists()
        assert not linked_output.with_name("linked.pending").exists()
        assert all(path.read_bytes() == data for path, data in original.items())
        assert decoy.read_bytes() == b"wrong checkpoint from lexical path normalization"


if __name__ == "__main__":
    main()

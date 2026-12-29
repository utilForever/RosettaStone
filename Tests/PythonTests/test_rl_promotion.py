# Copyright (c) 2026 Chris Ohk

import json
import os
import subprocess
import time
from pathlib import Path

import pytest

if "ROSETTA_RL_CLI" not in os.environ:
    pytest.skip("Run the RosettaRLPromotion CTest", allow_module_level=True)

import torch
from pyRosettaRL import PolicyValueNetwork, run_arena_evaluation, run_model_promotion
from replay_fixture import episode

SCHEMA_VERSIONS = {
    "artifact": 1,
    "model": 1,
    "observation": 1,
    "policy": 1,
    "sample": 1,
    "replay": 1,
    "episode": 3,
    "provenance": 1,
}


def write_json(path, value):
    path.write_text(json.dumps(value), encoding="utf-8")
    return path


@pytest.fixture
def promotion(tmp_path):
    root = tmp_path / "승격 artifacts"
    root.mkdir()
    model = PolicyValueNetwork()
    with torch.no_grad():
        for parameter in model.parameters():
            parameter.zero_()
    best = root / "best.pt"
    model.save_weights(best)
    with torch.no_grad():
        policy = dict(model.named_parameters())["policy.bias"]
        policy[0] = 10
        # Policy v1: Hero Power targeting the opposing hero beats uniform MCTS.
        policy[1 + 10 * 17 * 7 * 4 + 8 * 8 + 9] = 20
    candidate = root / "candidate.pt"
    model.save_weights(candidate)
    mage = {"id": "fixed_deck_mirror_v1", "fingerprint": "fnv1a64:062677ca83ef7642"}
    seed = {"game_seed": 1081, "search_seed": 42}
    manifest = {
        "format_version": 2,
        "status": "candidate_ready",
        "trainer": "python",
        "candidate": candidate.name,
        "initial_model": str(best),
        "schema_versions": SCHEMA_VERSIONS.copy(),
        "config": {
            "output_dir": root.as_posix(),
            "training_steps": 1,
            "training_seed": 1081,
            "replay_seed": 1081,
            **seed,
            "episodes": 1,
            "replay_episodes": [],
            "simulations": 2,
            "max_depth": 1,
            "batch_size": 4,
        },
        "losses": {"step": 1, "policy": 0.1, "value": 0.2, "total": 0.4},
        "episode_seeds": [seed],
        "episode_provenance": [
            {
                **seed,
                "version": 1,
                "start_player": 1,
                "sampling": None,
                "player1": mage,
                "player2": mage,
            }
        ],
        "batch_seeds": [1081],
        "episodes": [(root / "episode-0.rsep").as_posix()],
        "batches": [],
    }
    write_json(root / "manifest.json", manifest)
    config = {
        "candidate_manifest": "manifest.json",
        "best_model": best.name,
        "output_dir": "decision",
        "arena": {
            "seeds": [{"game_seed": 1082, "search_seed": 42}],
            "simulations": 2,
            "max_depth": 1,
        },
    }
    path = write_json(root / "promotion.json", config)
    return root, path, config, manifest


def assert_no_publication(root, original):
    assert (root / "best.pt").read_bytes() == original
    assert not (root / "decision").exists()
    assert not (root / "decision.pending").exists()
    assert not (root / "best.pt.promotion-lock").exists()


@pytest.mark.parametrize("frontend", ["cpp", "python"])
def test_accepts_candidate(promotion, frontend):
    root, path, config, manifest = promotion
    original = (root / "best.pt").read_bytes()
    candidate = (root / "candidate.pt").read_bytes()
    config["threshold"] = 1.0  # Equality at the configured threshold passes.
    write_json(path, config)
    if frontend == "cpp":
        with subprocess.Popen(
            [os.environ["ROSETTA_RL_CLI"], "promote", path],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
        ) as child:
            deadline = time.monotonic() + 60
            while child.poll() is None and time.monotonic() < deadline:
                assert (root / "best.pt").read_bytes() in (original, candidate)
                time.sleep(0.002)
            stdout, stderr = child.communicate(timeout=10)
            assert child.returncode == 0, stderr
        report = json.loads(stdout)
    else:
        report = json.loads(run_model_promotion(path))

    output = root / "decision"
    assert report == json.loads((output / "decision.json").read_text(encoding="utf-8"))
    assert report["format_version"] == 1
    assert report["decision"] == "accepted"
    assert report["threshold"] == 1.0
    assert report["schema_versions"] == manifest["schema_versions"]
    assert report["training"] == manifest
    runtime = report["runtime"]
    for key in ("torch_version", "engine_revision", "compiler", "platform"):
        assert isinstance(runtime[key], str) and runtime[key]
    assert "engine_dirty" in runtime
    assert runtime["execution"] == "cpu_float32_single_thread"
    for key in ("cards_sha256", "collectible_cards_sha256"):
        assert len(runtime[key]) == 64
        assert set(runtime[key]) <= set("0123456789abcdef")
    assert report["candidate"] == {
        "id": (output / "candidate.pt").as_posix(),
        "source": (root / "candidate.pt").as_posix(),
    }
    assert report["incumbent"] == {
        "id": (output / "incumbent.pt").as_posix(),
        "source": (root / "best.pt").as_posix(),
    }
    assert report["arena"]["score"] == 1.0
    assert report["arena"]["config"]["seeds"] == config["arena"]["seeds"]
    assert (output / "incumbent.pt").read_bytes() == original
    assert (output / "candidate.pt").read_bytes() == candidate
    assert (root / "best.pt").read_bytes() == candidate
    assert not (root / "decision.pending").exists()
    assert not (root / "best.pt.promotion-lock").exists()

    # Shared loading and replay checks only need one frontend.
    if frontend == "python":
        return

    # Both bindings and a separate native consumer load the published weights.
    loaded = PolicyValueNetwork()
    loaded.load_weights(root / "best.pt")
    archived = PolicyValueNetwork()
    archived.load_weights(output / "candidate.pt")
    for actual, expected in zip(
        loaded.parameters(), archived.parameters(), strict=True
    ):
        assert torch.equal(actual, expected)
    check = write_json(
        root / "load.json",
        {**config["arena"], "candidate": "best.pt", "incumbent": "best.pt"},
    )
    result = subprocess.run(
        [os.environ["ROSETTA_RL_CLI"], "arena", check],
        check=True,
        capture_output=True,
        text=True,
        encoding="utf-8",
    )
    assert json.loads(result.stdout)["score"] == 0.5

    # The decision remains reproducible after the mutable source files change.
    (root / "candidate.pt").write_bytes(b"later candidate")
    (root / "best.pt").write_bytes(b"later incumbent")
    assert json.loads(run_arena_evaluation(output / "arena.json")) == report["arena"]


def test_rejected_candidate_preserves_incumbent_and_records_result(promotion):
    root, path, _, manifest = promotion
    original = (root / "best.pt").read_bytes()
    model = PolicyValueNetwork()
    model.load_weights(root / "best.pt")
    with torch.no_grad():
        # Keep the tied policy while making an incorrect replacement observable.
        dict(model.named_parameters())["value.bias"].fill_(0.25)
    model.save_weights(root / "candidate.pt")
    assert (root / "candidate.pt").read_bytes() != original
    report = json.loads(run_model_promotion(path))
    assert report["decision"] == "rejected"
    assert report["threshold"] == 0.55
    assert report["arena"]["score"] == 0.5
    assert report["training"]["losses"] == manifest["losses"]
    assert (root / "best.pt").read_bytes() == original
    assert (root / "decision" / "incumbent.pt").read_bytes() == original
    assert not (root / "best.pt.promotion-lock").exists()


def test_first_promotion_evaluates_uniform_incumbent(promotion):
    root, path, _, _ = promotion
    (root / "best.pt").unlink()
    report = json.loads(run_model_promotion(path))
    assert report["decision"] == "accepted"
    assert report["incumbent"] == {"id": "uniform_policy_v1", "source": None}
    assert report["arena"]["config"]["incumbent"] is None
    assert (root / "best.pt").read_bytes() == (root / "candidate.pt").read_bytes()


def test_promotes_manifest_produced_by_native_iteration(promotion):
    root, path, config, fixture = promotion
    original = (root / "best.pt").read_bytes()
    replay = root / "이전 게임.rsep"
    imported = {**fixture["episode_provenance"][0], "game_seed": 77}
    replay.write_bytes(episode(1, provenance=imported))
    iteration = write_json(
        root / "iteration.json",
        {
            "output_dir": "run",
            "best_model": "best.pt",
            "episodes": 1,
            "replay_episodes": [replay.name],
            "matchup_sampling": {"seed": 1132, "allow_mirrors": False},
            "batch_size": 1,
            "training_steps": 1,
            "simulations": 2,
            "max_depth": 1,
            "max_decisions": 512,
            "root_noise_fraction": 0,
            "temperature": 0,
            "game_seed": 1081,
            "search_seed": 42,
            "replay_seed": 1081,
            "training_seed": 1081,
        },
    )
    result = subprocess.run(
        [os.environ["ROSETTA_RL_CLI"], "iterate", iteration],
        check=True,
        capture_output=True,
        text=True,
        encoding="utf-8",
    )
    manifest_path = Path(result.stdout.strip())
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    assert manifest["trainer"] == "cpp"
    assert manifest["losses"]["step"] == 1
    assert manifest["schema_versions"] == SCHEMA_VERSIONS
    assert manifest["episode_provenance"][0] == imported
    assert (root / "best.pt").read_bytes() == original

    config["candidate_manifest"] = str(manifest_path)
    config["arena"]["matchup_sampling"] = manifest["config"]["matchup_sampling"]
    write_json(path, config)

    # Even a matching manifest checksum cannot excuse a replaced replay file.
    replay.write_bytes(episode(1, provenance={**imported, "game_seed": 78}))
    with pytest.raises(RuntimeError, match="Inconsistent replay episode provenance"):
        run_model_promotion(path)
    assert_no_publication(root, original)

    # With the original archived, the recorded paths and metadata must stay paired.
    replay.unlink()
    other = (root / "other.rsep").as_posix()
    for change in (
        {
            "episode_provenance": [
                {**imported, "game_seed": 78},
                manifest["episode_provenance"][1],
            ]
        },
        {
            "episodes": [other, manifest["episodes"][1]],
            "config": {**manifest["config"], "replay_episodes": [other]},
        },
    ):
        write_json(manifest_path, {**manifest, **change})
        with pytest.raises(RuntimeError, match="Invalid episode provenance checksum"):
            run_model_promotion(path)
        assert_no_publication(root, original)

    write_json(manifest_path, manifest)
    report = json.loads(run_model_promotion(path))
    assert report["training"] == manifest
    first, second = report["arena"]["games"]
    assert first["provenance"] == second["provenance"]
    for field in ("player1", "player2", "sampling"):
        assert first["provenance"][field] == manifest["episode_provenance"][1][field]
    assert report["decision"] in ("accepted", "rejected")
    assert report["schema_versions"] == manifest["schema_versions"]
    archived = Path(report["candidate"]["id"]).read_bytes()
    assert archived == Path(manifest["candidate"]).read_bytes()
    expected = archived if report["decision"] == "accepted" else original
    assert (root / "best.pt").read_bytes() == expected


@pytest.mark.parametrize(
    "change",
    [
        {"output_dir": "best.pt"},
        {"output_dir": "best.pt/nested"},
        {"output_dir": "best.pt.promotion-lock/nested"},
        {"best_model": "decision/best.pt"},
        {"best_model": "decision.pending/best.pt"},
    ],
)
def test_bootstrap_rejects_overlapping_publication_paths(promotion, change):
    root, path, config, _ = promotion
    (root / "best.pt").unlink()
    config.update(change)
    write_json(path, config)
    original = {item: item.read_bytes() for item in root.iterdir()}
    with pytest.raises(RuntimeError):
        run_model_promotion(path)
    assert not (root / config["best_model"]).exists()
    assert not (root / config["output_dir"]).exists()
    assert set(root.iterdir()) == set(original)
    assert all(item.read_bytes() == data for item, data in original.items())


@pytest.mark.parametrize("name", ["candidate.pt", "best.pt"])
def test_incompatible_weights_never_publish(promotion, name):
    root, path, _, _ = promotion
    damaged = root / name
    # Torch's filename overload cannot open Unicode paths on Windows.
    with damaged.open("rb") as source:
        archive = torch.jit.load(source)
    archive.model_version = 2
    with damaged.open("wb") as target:
        torch.jit.save(archive, target)
    original = (root / "best.pt").read_bytes()
    with pytest.raises(
        RuntimeError, match="Incompatible weight artifact model_version"
    ):
        run_model_promotion(path)
    assert_no_publication(root, original)


@pytest.mark.parametrize(
    "field,version",
    [
        ("artifact", 2),
        ("model", 2),
        ("observation", 2),
        ("policy", 2),
        ("sample", 2),
        ("replay", 2),
        ("artifact", True),
        ("artifact", 1.0),
        ("episode", 1),
        ("episode", 2),
        ("provenance", 2),
    ],
)
def test_incompatible_manifest_schema_never_publishes(promotion, field, version):
    root, path, _, manifest = promotion
    original = (root / "best.pt").read_bytes()
    manifest["schema_versions"][field] = version
    write_json(root / "manifest.json", manifest)
    with pytest.raises(RuntimeError):
        run_model_promotion(path)
    assert_no_publication(root, original)


@pytest.mark.parametrize(
    "change",
    [
        {"version": 2},
        {"version": 1.0},
        {"game_seed": 1082},
        {
            "player2": {
                "id": "fixed_deck_mirror_v1",
                "fingerprint": "fnv1a64:0000000000000000",
            }
        },
    ],
)
def test_incompatible_episode_provenance_never_publishes(promotion, change):
    root, path, _, manifest = promotion
    original = (root / "best.pt").read_bytes()
    manifest["episode_provenance"][0].update(change)
    write_json(root / "manifest.json", manifest)
    with pytest.raises((ValueError, RuntimeError)):
        run_model_promotion(path)
    assert_no_publication(root, original)


@pytest.mark.parametrize(
    "problem, error",
    [
        ("provenance", "Inconsistent replay episode provenance"),
        ("version_type", "Inconsistent replay episode provenance"),
        ("checksum", "Invalid episode checksum"),
        ("missing", "Cannot verify missing replay episode"),
    ],
)
def test_unverified_imported_episode_never_publishes(promotion, problem, error):
    root, path, _, manifest = promotion
    original = (root / "best.pt").read_bytes()
    replay = root / "archived match.rsep"
    imported = {**manifest["episode_provenance"][0], "game_seed": 77}
    data = bytearray(episode(1, provenance=imported))
    if problem == "provenance":
        imported["game_seed"] = 78  # Valid metadata for a different game.
    elif problem == "version_type":
        imported["version"] = 1.0
    elif problem == "checksum":
        data[-1] ^= 1
    if problem != "missing":
        replay.write_bytes(data)
    manifest["config"]["replay_episodes"] = [replay.as_posix()]
    manifest["episodes"].insert(0, replay.as_posix())
    manifest["episode_provenance"].insert(0, imported)
    write_json(root / "manifest.json", manifest)
    with pytest.raises((ValueError, RuntimeError), match=error):
        run_model_promotion(path)
    assert_no_publication(root, original)


def test_generated_episode_order_after_imported_replays(promotion):
    root, path, _, manifest = promotion
    original = (root / "best.pt").read_bytes()
    replay = (root / "archived match.rsep").as_posix()
    manifest["config"].update(episodes=2, replay_episodes=[replay])
    seed = {"game_seed": 1082, "search_seed": 43}
    manifest["episode_seeds"].append(seed)
    first = manifest["episode_provenance"][0]
    manifest["episode_provenance"] = [
        {**first, "game_seed": 77},
        first,
        {**first, **seed},
    ]
    Path(replay).write_bytes(episode(1, provenance=manifest["episode_provenance"][0]))
    generated = [(root / f"episode-{i}.rsep").as_posix() for i in range(2)]

    other = root.parent / "episode-0.rsep"
    other.write_bytes(episode(1, provenance=first))
    for invalid in (generated[::-1], [other.as_posix(), generated[1]]):
        manifest["episodes"] = [replay, *invalid]
        write_json(root / "manifest.json", manifest)
        with pytest.raises(RuntimeError, match="Inconsistent generated episode path"):
            run_model_promotion(path)
        assert_no_publication(root, original)

    manifest["episodes"] = [replay, *generated]
    write_json(root / "manifest.json", manifest)
    assert json.loads(run_model_promotion(path))["training"] == manifest


@pytest.mark.parametrize(
    "change",
    [
        {"format_version": 1},
        {"format_version": True},
        {"trainer": "unknown"},
        {"episode_provenance": []},
        {"episodes": [None]},
        {"status": "incomplete"},
        {"config": []},
        {"losses": {"step": 0, "policy": 0.1, "value": 0.2, "total": 0.4}},
        {"losses": {"step": 2, "policy": 0.1, "value": 0.2, "total": 0.4}},
        {"losses": {"step": 1, "policy": None, "value": 0.2, "total": 0.4}},
    ],
)
def test_invalid_training_metadata_never_publishes(promotion, change):
    root, path, _, manifest = promotion
    original = (root / "best.pt").read_bytes()
    write_json(root / "manifest.json", {**manifest, **change})
    with pytest.raises((ValueError, RuntimeError)):
        run_model_promotion(path)
    assert_no_publication(root, original)


@pytest.mark.parametrize(
    "change",
    [
        {"threshold": 0.5},
        {"threshold": 1.01},
        {"threshold": True},
        {"threshold": "0.55"},
        {"unknown": 1},
        {"arena": {"seeds": []}},
        {"arena": {"suite": "validation_v1"}},
        {"arena": {"suite": "final_v1"}},
        {
            "arena": {
                "seeds": [{"game_seed": 1082, "search_seed": 42}],
                "simulations": 2,
                "max_depth": 1,
                "max_decisions": 1,
            }
        },
    ],
)
def test_invalid_or_incomplete_evaluation_never_publishes(promotion, change):
    root, path, config, _ = promotion
    original = (root / "best.pt").read_bytes()
    write_json(path, {**config, **change})
    with pytest.raises((ValueError, RuntimeError)):
        run_model_promotion(path)
    assert_no_publication(root, original)


@pytest.mark.parametrize(
    "field", ["candidate_manifest", "best_model", "output_dir", "arena"]
)
def test_missing_required_setting_never_publishes(promotion, field):
    root, path, config, _ = promotion
    original = (root / "best.pt").read_bytes()
    del config[field]
    write_json(path, config)
    with pytest.raises((ValueError, RuntimeError)):
        run_model_promotion(path)
    assert_no_publication(root, original)


@pytest.mark.parametrize("pending", ["decision.pending", "best.pt.promotion-lock"])
def test_interrupted_staging_is_not_reused_or_removed(promotion, pending):
    root, path, _, _ = promotion
    original = (root / "best.pt").read_bytes()
    staging = root / pending
    staging.mkdir()
    partial = staging / "best.pt"
    partial.write_bytes(b"interrupted partial write")
    with pytest.raises(RuntimeError):
        run_model_promotion(path)
    assert partial.read_bytes() == b"interrupted partial write"
    assert (root / "best.pt").read_bytes() == original
    assert not (root / "decision").exists()


@pytest.mark.parametrize(
    "output",
    [
        "BEST.PT",
        "BEST.PT/nested",
        "BEST.PT.PROMOTION-LOCK/nested",
    ],
)
def test_bootstrap_rejects_case_aliases_of_best_and_lock(promotion, output):
    root, path, config, _ = promotion
    if not (root / "BEST.PT").exists():
        pytest.skip("requires a case-insensitive filesystem")
    (root / "best.pt").unlink()
    write_json(path, {**config, "output_dir": output})
    with pytest.raises(RuntimeError):
        run_model_promotion(path)
    assert not (root / "best.pt").exists()
    assert not (root / "best.pt.promotion-lock").exists()
    assert not (root / output).exists()
    assert not (root / (output + ".pending")).exists()


def test_final_copy_failure_preserves_best_and_accepted_decision(promotion):
    root, path, _, _ = promotion
    original = (root / "best.pt").read_bytes()
    candidate = (root / "candidate.pt").read_bytes()
    lock = root / "best.pt.promotion-lock"
    with subprocess.Popen(
        [os.environ["ROSETTA_RL_CLI"], "promote", path],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
    ) as child:
        try:
            deadline = time.monotonic() + 30
            while child.poll() is None and time.monotonic() < deadline:
                try:
                    # Obstruct only the final copy, after promotion owns its lock.
                    (lock / "best.pt").mkdir()
                    break
                except FileNotFoundError:
                    time.sleep(0.001)
            else:
                pytest.fail("Promotion exited or timed out before failure injection")
            stdout, stderr = child.communicate(timeout=60)
        finally:
            if child.poll() is None:
                child.kill()
                child.communicate(timeout=10)

    assert child.returncode != 0
    assert stderr
    assert not stdout.strip()
    output = root / "decision"
    report = json.loads((output / "decision.json").read_text(encoding="utf-8"))
    assert report["decision"] == "accepted"
    assert report["arena"]["score"] == 1.0
    assert (output / "candidate.pt").read_bytes() == candidate
    assert (output / "incumbent.pt").read_bytes() == original
    assert (output / "arena.json").is_file()
    assert (root / "best.pt").read_bytes() == original
    assert not (root / "decision.pending").exists()
    assert not lock.exists()


def test_killed_evaluation_preserves_best_and_blocks_unsafe_retry(promotion):
    root, path, config, _ = promotion
    original = (root / "best.pt").read_bytes()
    config["arena"]["seeds"] *= 10000
    write_json(path, config)
    with subprocess.Popen(
        [os.environ["ROSETTA_RL_CLI"], "promote", path],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    ) as child:
        try:
            marker = root / "decision.pending" / "arena.json"
            deadline = time.monotonic() + 30
            while (
                not marker.exists()
                and child.poll() is None
                and time.monotonic() < deadline
            ):
                time.sleep(0.01)
            assert child.poll() is None, child.communicate()
            assert marker.exists(), "Promotion did not reach the staged evaluation"
        finally:
            child.kill()
            child.communicate(timeout=10)
    assert (root / "best.pt").read_bytes() == original
    assert not (root / "decision").exists()
    assert (root / "best.pt.promotion-lock").is_dir()
    assert (root / "decision.pending").is_dir()
    with pytest.raises(RuntimeError):
        run_model_promotion(path)
    assert (root / "best.pt").read_bytes() == original


@pytest.mark.skipif(os.name != "posix", reason="requires a POSIX file size limit")
def test_short_write_preserves_best(promotion):
    import resource
    import signal

    root, path, _, _ = promotion
    original = (root / "best.pt").read_bytes()

    def limit_writes():
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
        resource.setrlimit(resource.RLIMIT_FSIZE, (32768, 32768))

    result = subprocess.run(
        [os.environ["ROSETTA_RL_CLI"], "promote", path],
        preexec_fn=limit_writes,
        capture_output=True,
    )
    assert result.returncode != 0
    assert result.stderr
    assert_no_publication(root, original)

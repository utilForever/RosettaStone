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
    manifest = {
        "format_version": 1, "status": "candidate_ready", "trainer": "python",
        "candidate": candidate.name, "initial_model": str(best),
        "schema_versions": dict.fromkeys(
            ("artifact", "model", "observation", "policy", "sample", "replay"), 1),
        "config": {"training_steps": 1, "training_seed": 1081, "replay_seed": 1081,
                   "game_seed": 1081, "search_seed": 42, "simulations": 2,
                   "max_depth": 1, "batch_size": 4},
        "losses": {"step": 1, "policy": 0.1, "value": 0.2, "total": 0.4},
        "episode_seeds": [{"game_seed": 1081, "search_seed": 42}],
        "batch_seeds": [1081], "episodes": [], "batches": [],
    }
    write_json(root / "manifest.json", manifest)
    config = {
        "candidate_manifest": "manifest.json", "best_model": best.name,
        "output_dir": "decision",
        "arena": {"seeds": [{"game_seed": 1082, "search_seed": 42}],
                  "simulations": 2, "max_depth": 1},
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
        with subprocess.Popen([os.environ["ROSETTA_RL_CLI"], "promote", path],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              text=True, encoding="utf-8") as child:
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
    assert report["candidate"] == {"id": str(output / "candidate.pt"),
                                    "source": str(root / "candidate.pt")}
    assert report["incumbent"] == {"id": str(output / "incumbent.pt"),
                                    "source": str(root / "best.pt")}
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
    for actual, expected in zip(loaded.parameters(), archived.parameters(), strict=True):
        assert torch.equal(actual, expected)
    check = write_json(root / "load.json", {
        **config["arena"], "candidate": "best.pt", "incumbent": "best.pt"})
    result = subprocess.run([os.environ["ROSETTA_RL_CLI"], "arena", check],
                            check=True, capture_output=True, text=True, encoding="utf-8")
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
    root, path, config, _ = promotion
    original = (root / "best.pt").read_bytes()
    iteration = write_json(root / "iteration.json", {
        "output_dir": "run", "best_model": "best.pt", "episodes": 1,
        "batch_size": 1, "training_steps": 1, "simulations": 2,
        "max_depth": 1, "max_decisions": 512, "root_noise_fraction": 0,
        "temperature": 0, "game_seed": 1081, "search_seed": 42,
        "replay_seed": 1081, "training_seed": 1081,
    })
    result = subprocess.run([os.environ["ROSETTA_RL_CLI"], "iterate", iteration],
                            check=True, capture_output=True, text=True, encoding="utf-8")
    manifest_path = Path(result.stdout.strip())
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    assert manifest["trainer"] == "cpp"
    assert manifest["losses"]["step"] == 1
    assert manifest["schema_versions"] == dict.fromkeys(
        ("artifact", "model", "observation", "policy", "sample", "replay"), 1)
    assert (root / "best.pt").read_bytes() == original

    config["candidate_manifest"] = str(manifest_path)
    write_json(path, config)
    report = json.loads(run_model_promotion(path))
    assert report["training"] == manifest
    assert report["decision"] in ("accepted", "rejected")
    assert report["schema_versions"] == manifest["schema_versions"]
    archived = Path(report["candidate"]["id"]).read_bytes()
    assert archived == Path(manifest["candidate"]).read_bytes()
    expected = archived if report["decision"] == "accepted" else original
    assert (root / "best.pt").read_bytes() == expected


@pytest.mark.parametrize("name", ["candidate.pt", "best.pt"])
def test_incompatible_weights_never_publish(promotion, name):
    root, path, _, _ = promotion
    damaged = root / name
    archive = torch.jit.load(str(damaged))
    archive.model_version = 2
    archive.save(str(damaged))
    original = (root / "best.pt").read_bytes()
    with pytest.raises(RuntimeError, match="Incompatible weight artifact model_version"):
        run_model_promotion(path)
    assert_no_publication(root, original)


@pytest.mark.parametrize("field", ["artifact", "model", "observation", "policy",
                                   "sample", "replay"])
def test_incompatible_manifest_schema_never_publishes(promotion, field):
    root, path, _, manifest = promotion
    original = (root / "best.pt").read_bytes()
    manifest["schema_versions"][field] = 2
    write_json(root / "manifest.json", manifest)
    with pytest.raises(RuntimeError):
        run_model_promotion(path)
    assert_no_publication(root, original)

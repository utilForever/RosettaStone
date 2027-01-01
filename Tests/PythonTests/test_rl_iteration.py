# Copyright (c) 2026 Chris Ohk

import json
import math
import os
import struct
import subprocess
import sys
from contextlib import contextmanager
from pathlib import Path

import pytest

if "ROSETTA_RL_CLI" not in os.environ:
    pytest.skip("Run the RosettaRLIteration CTest", allow_module_level=True)

import torch
from pyRosetta import supported_deck_manifest
from pyRosettaRL import PolicyValueNetwork, load_training_batch, run_training_iteration
from replay_fixture import fnv1a64
from rosetta_rl_iteration import run_iteration
from rosetta_rl_trainer import train

MAGE = "fixed_deck_mirror_v1"
WARRIOR = "wild_warrior_minions_v1"
RECORD_SIZE = struct.calcsize("<4sII444i4846s4846ff")


def write_config(root, name, **changes):
    config = {
        "output_dir": name,
        "episodes": 1,
        "replay_capacity": 64,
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
        **changes,
    }
    path = root / f"{name}.json"
    path.write_text(json.dumps(config), encoding="utf-8")
    return path


def provenance_offset(data):
    magic, version, count = struct.unpack_from("<4sII", data)
    assert (magic, version) == (b"RSEP", 3)
    return 12 + count * RECORD_SIZE


def read_manifest(root, name):
    path = root / name / "manifest.json"
    manifest = json.loads(path.read_text(encoding="utf-8"))
    assert manifest["format_version"] == 2
    assert manifest["status"] == "candidate_ready"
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
    assert manifest["losses"]["step"] == manifest["config"]["training_steps"]
    assert all(
        math.isfinite(manifest["losses"][key]) for key in ("policy", "value", "total")
    )
    assert not (root / f"{name}.pending").exists()
    for key in ("initial_model", "candidate"):
        assert Path(manifest[key]).is_file()
    for key in ("episodes", "batches"):
        assert all(Path(item).is_file() for item in manifest[key])
    encoded = json.dumps(
        [manifest["episodes"], manifest["episode_provenance"]],
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
    ).encode()
    assert manifest["episode_provenance_checksum"] == fnv1a64(encoded)
    for path, provenance in zip(
        manifest["episodes"], manifest["episode_provenance"], strict=True
    ):
        data = Path(path).read_bytes()
        assert json.loads(data[provenance_offset(data) : -8]) == provenance
    return manifest


@pytest.fixture(scope="module")
def native_run(tmp_path_factory):
    root = tmp_path_factory.mktemp("iteration")
    config = write_config(root, "native")
    subprocess.run([os.environ["ROSETTA_RL_CLI"], "iterate", config], check=True)
    manifest = read_manifest(root, "native")
    paths = [root / "native" / "manifest.json"]
    paths += [Path(manifest[key]) for key in ("initial_model", "candidate")]
    paths += [Path(path) for path in manifest["episodes"] + manifest["batches"]]
    return root, manifest, {path: path.read_bytes() for path in paths}


def assert_preserved(snapshot):
    assert all(path.read_bytes() == data for path, data in snapshot.items())


def load_model(path):
    model = PolicyValueNetwork().eval()
    model.load_weights(path)
    return model


def test_python_iteration_matches_native_and_repeats(native_run):
    root, native, snapshot = native_run
    best = native["initial_model"]
    direct_config = write_config(root, "python")
    previous_dtype = torch.get_default_dtype()
    try:
        torch.set_default_dtype(torch.float64)
        result = run_iteration(direct_config)
        assert torch.get_default_dtype() == torch.float64
    finally:
        torch.set_default_dtype(previous_dtype)
    assert Path(result) == root / "python" / "manifest.json"
    python = read_manifest(root, "python")
    assert python["trainer"] == "python"
    assert python["episode_seeds"] == [{"game_seed": 1081, "search_seed": 42}]
    assert python["batch_seeds"] == [1081, 1082]

    # A manifest's fully resolved defaults (including null best_model) are reusable.
    repeated_config = root / "repeat.json"
    repeated_config.write_text(
        json.dumps({**native["config"], "output_dir": "repeat"}), encoding="utf-8"
    )
    subprocess.run(
        [sys.executable, "-m", "rosetta_rl_iteration", repeated_config], check=True
    )
    repeated = read_manifest(root, "repeat")
    initial = dict(load_model(best).named_parameters())
    expected = load_model(native["candidate"])
    assert any(
        not torch.equal(parameter, initial[name])
        for name, parameter in expected.named_parameters()
    )

    for actual in (python, repeated):
        assert actual["losses"] == pytest.approx(native["losses"], rel=1e-5, abs=1e-6)
        for name, parameter in load_model(actual["initial_model"]).named_parameters():
            torch.testing.assert_close(parameter, initial[name], rtol=0, atol=0)
        for key in ("episodes", "batches"):
            assert len(actual[key]) == len(native[key])
            for path, reference in zip(actual[key], native[key], strict=True):
                assert Path(path).read_bytes() == Path(reference).read_bytes()
        candidate = load_model(actual["candidate"])
        for (name, parameter), (expected_name, reference) in zip(
            candidate.named_parameters(), expected.named_parameters(), strict=True
        ):
            assert name == expected_name
            assert torch.isfinite(parameter).all()
            torch.testing.assert_close(parameter, reference, rtol=1e-5, atol=1e-6)
        observations = load_training_batch(actual["batches"][-1])[0]
        with torch.no_grad():
            for output, reference in zip(
                candidate(observations), expected(observations), strict=True
            ):
                torch.testing.assert_close(output, reference, rtol=1e-5, atol=1e-6)
    assert_preserved(snapshot)


@pytest.mark.parametrize("sampled", [False, True])
def test_asymmetric_self_play_matches_native(tmp_path, sampled):
    matchup = {"player1": WARRIOR, "player2": MAGE}
    sampling = {"deck_ids": [WARRIOR, MAGE], "seed": 37, "allow_mirrors": False}
    settings = (
        {"matchup_sampling": sampling, "episodes": 2}
        if sampled
        else {"matchup": matchup}
    )
    config = write_config(tmp_path, "native", **settings)
    subprocess.run([os.environ["ROSETTA_RL_CLI"], "iterate", config], check=True)
    run_iteration(write_config(tmp_path, "python", **settings))

    native = read_manifest(tmp_path, "native")
    python = read_manifest(tmp_path, "python")
    for key, value in settings.items():
        assert native["config"][key] == python["config"][key] == value
    assert native["episode_provenance"] == python["episode_provenance"]
    assert len(native["episode_provenance"]) == native["config"]["episodes"]
    heroes = {7: WARRIOR, 637: MAGE}  # Garrosh, Jaina
    for index, provenance in enumerate(native["episode_provenance"]):
        episode = Path(native["episodes"][index]).read_bytes()
        assert Path(python["episodes"][index]).read_bytes() == episode
        # RSEP and RSSP headers precede the first observation. Player 1 starts.
        opening = struct.unpack_from("<444i", episode, 12 + 12)
        decks = {"player1": heroes[opening[26]], "player2": heroes[opening[37]]}
        assert set(decks.values()) == {WARRIOR, MAGE}
        if not sampled:
            assert decks == matchup
        expected = {
            "version": 1,
            "game_seed": 1081 + index,
            "search_seed": 42 + index,
            "start_player": 1,
            "sampling": {**sampling, "index": index} if sampled else None,
        }
        for seat, deck in decks.items():
            expected[seat] = {
                "id": deck,
                "fingerprint": supported_deck_manifest(deck).fingerprint(),
            }
        assert provenance == expected

    if sampled:
        first, second = (Path(path).read_bytes() for path in native["episodes"])
        # Transplant a valid provenance trailer and its checksum onto other samples.
        swapped = (
            first[: provenance_offset(first)] + second[provenance_offset(second) :]
        )
        assert_invalid_replay_rejected(tmp_path, native, swapped)


def test_iteration_retains_ordered_replay_input(native_run):
    root, previous, snapshot = native_run
    name = "재현 반복"
    config = write_config(
        root,
        name,
        output_dir=f"{name}/",
        best_model=previous["candidate"],
        replay_episodes=previous["episodes"],
        replay_capacity=4096,
        matchup_sampling={"seed": 0},
    )
    previous_dtype = torch.get_default_dtype()
    torch.set_default_dtype(torch.float64)
    try:
        run_iteration(config)
    finally:
        torch.set_default_dtype(previous_dtype)
    manifest = read_manifest(root, name)
    assert manifest["episodes"][:-1] == previous["episodes"]
    assert manifest["episode_provenance"][:-1] == previous["episode_provenance"]
    sampling = {"seed": 0, "deck_ids": [MAGE, WARRIOR], "allow_mirrors": True}
    assert manifest["config"]["matchup_sampling"] == sampling
    assert manifest["episode_provenance"][-1]["sampling"] == {**sampling, "index": 0}
    counts = [
        struct.unpack_from("<4sII", Path(path).read_bytes())[2]
        for path in manifest["episodes"]
    ]
    assert manifest["replay_size"] == sum(counts)
    compute = manifest["compute"]
    assert compute["environment_interactions"] == counts[-1]
    assert compute["training_samples"] == 8
    assert 0 < compute["training_seconds"] <= compute["elapsed_seconds"] < math.inf
    assert manifest["config"]["best_model"] == previous["candidate"]
    assert all(
        parameter.dtype == torch.float32
        for parameter in load_model(manifest["candidate"]).parameters()
    )
    assert_preserved(snapshot)


@pytest.mark.parametrize("failure", ["raises", "missing", "truncated", "incompatible"])
def test_failed_trainer_never_publishes_candidate(native_run, failure):
    root, previous, snapshot = native_run
    name = f"failure-{failure}"
    config = write_config(
        root,
        name,
        best_model=previous["initial_model"],
        replay_episodes=previous["episodes"],
    )

    def trainer(initial, batches, candidate):
        assert Path(initial).is_file()
        assert len(batches) == 2
        assert all(Path(path).is_file() for path in batches)
        if failure == "raises":
            raise RuntimeError("injected training failure")
        if failure == "truncated":
            Path(candidate).write_bytes(Path(initial).read_bytes()[:32])
        elif failure == "incompatible":
            torch.save({"weights": torch.zeros(1)}, candidate)
        return (1.0, 1.0, 2.0)

    with pytest.raises(RuntimeError):
        run_training_iteration(config, "python", trainer)
    assert not (root / name).exists()
    assert not (root / f"{name}.pending").exists()
    assert_preserved(snapshot)


def test_trainer_cannot_overwrite_initial_weights(native_run):
    root, previous, snapshot = native_run
    name = "in-place-training"
    config = write_config(
        root, name, training_steps=1, replay_episodes=previous["episodes"]
    )

    def trainer(initial, batches, candidate):
        losses = train(load_model(initial), map(load_training_batch, batches), initial)
        Path(candidate).write_bytes(Path(initial).read_bytes())
        return losses

    with pytest.raises(RuntimeError, match="initial"):
        run_training_iteration(config, "python", trainer)
    assert not (root / name).exists()
    assert not (root / f"{name}.pending").exists()
    assert_preserved(snapshot)


@pytest.mark.parametrize(
    "losses", [None, (1.0, float("nan"), 2.0), (1.0, 1.0, float("inf"))]
)
def test_invalid_trainer_losses_never_publish_candidate(native_run, tmp_path, losses):
    _, previous, snapshot = native_run
    config = write_config(
        tmp_path, "invalid-losses", best_model=previous["initial_model"]
    )

    def trainer(initial, batches, candidate):
        Path(candidate).write_bytes(Path(initial).read_bytes())
        return losses

    with pytest.raises(RuntimeError):
        run_training_iteration(config, "python", trainer)
    assert not (tmp_path / "invalid-losses").exists()
    assert not (tmp_path / "invalid-losses.pending").exists()
    assert_preserved(snapshot)


@contextmanager
def unchanged_torch_state():
    original_threads = torch.get_num_threads()
    original_rng = torch.get_rng_state()
    original_dtype = torch.get_default_dtype()
    try:
        torch.set_num_threads(2)
        torch.default_generator.manual_seed(1337)
        torch.set_default_dtype(torch.float64)
        rng = torch.get_rng_state()
        yield
        assert torch.get_num_threads() == 2
        assert torch.equal(torch.get_rng_state(), rng)
        assert torch.get_default_dtype() == torch.float64
    finally:
        torch.set_num_threads(original_threads)
        torch.set_rng_state(original_rng)
        torch.set_default_dtype(original_dtype)


def assert_invalid_replay_rejected(root, previous, data):
    broken = root / "broken.rsep"
    broken.write_bytes(data)
    config = write_config(
        root,
        "broken-replay",
        best_model=previous["candidate"],
        replay_episodes=[previous["episodes"][0], str(broken)],
    )
    trained = False

    def trainer(*args):
        nonlocal trained
        trained = True

    with unchanged_torch_state(), pytest.raises((ValueError, RuntimeError)):
        run_training_iteration(config, "python", trainer)
    assert not trained
    assert not (root / "broken-replay").exists()
    assert not (root / "broken-replay.pending").exists()


def test_invalid_replay_is_rejected_before_training(native_run):
    root, previous, snapshot = native_run
    episode = Path(previous["episodes"][0]).read_bytes()
    assert_invalid_replay_rejected(root, previous, episode[:-1])
    assert_preserved(snapshot)


@pytest.mark.parametrize("exists", [False, True])
def test_invalid_best_leaves_no_candidate(tmp_path, exists):
    best = tmp_path / "best.pt"
    if exists:
        best.write_bytes(b"incomplete best model")
    config = write_config(tmp_path, "bad-best", best_model="best.pt")
    with pytest.raises(RuntimeError):
        run_iteration(config)
    assert not (tmp_path / "bad-best").exists()
    assert not (tmp_path / "bad-best.pending").exists()
    if exists:
        assert best.read_bytes() == b"incomplete best model"
    else:
        assert not best.exists()


@pytest.mark.parametrize(
    "changes",
    [
        {"episodes": 0},
        {"episodes": True},
        {"batch_size": -1},
        {"training_steps": 1.5},
        {"game_seed": 2**32},
        {"search_seed": -1},
        {"suite": "validation_v1"},
        {"suite": "final_v1"},
        {"unknown_option": 1},
        {"replay_seed": 2**32 - 1},
        {"root_noise_fraction": 2},
        {"exploration": True},
        {"temperature": "1"},
        {"root_noise_alpha": 0},
        {"output_dir": ""},
        {"output_dir": None},
        {"best_model": False},
        {"replay_episodes": [None]},
        {"matchup": {"player1": MAGE}},
        {"matchup": {"player1": MAGE, "player2": False}},
        {"matchup_sampling": {}},
        {"matchup_sampling": {"seed": True}},
        {"matchup_sampling": {"seed": 2**32}},
        {"matchup_sampling": {"seed": 42, "allow_mirrors": 1}},
        {"matchup_sampling": {"seed": 42, "deck_ids": []}},
        {"matchup_sampling": {"seed": 42, "deck_ids": [MAGE, MAGE]}},
        {"matchup_sampling": {"seed": 42, "deck_ids": [MAGE, "missing"]}},
        {
            "matchup": {"player1": MAGE, "player2": WARRIOR},
            "matchup_sampling": {"seed": 42},
        },
    ],
)
def test_invalid_configuration_leaves_no_artifacts(tmp_path, changes):
    config = write_config(tmp_path, "invalid", **changes)
    with pytest.raises((ValueError, RuntimeError)):
        run_iteration(config)
    assert not (tmp_path / "invalid").exists()
    assert not (tmp_path / "invalid.pending").exists()


def test_training_suite_rejects_final_game_seed(tmp_path):
    config = tmp_path / "iteration.json"
    settings = {"suite": "training_v1", "output_dir": "run", "game_seed": 61000}
    config.write_text(json.dumps(settings), encoding="utf-8")
    with pytest.raises(RuntimeError, match="Cannot override suite setting: game_seed"):
        run_iteration(config)
    assert not (tmp_path / "run").exists()
    assert not (tmp_path / "run.pending").exists()


@pytest.mark.parametrize("seat, invalid_id", [("player1", "missing"), ("player2", "")])
def test_unknown_deck_leaves_torch_and_output_untouched(tmp_path, seat, invalid_id):
    matchup = {"player1": MAGE, "player2": WARRIOR}
    matchup[seat] = invalid_id
    config = write_config(
        tmp_path, "invalid", output_dir="new/path/run", matchup=matchup
    )
    with unchanged_torch_state():
        with pytest.raises(ValueError, match="Unknown supported deck ID"):
            run_iteration(config)
        assert not (tmp_path / "new").exists()


def test_best_policy_drives_self_play(native_run, tmp_path):
    _, native, _ = native_run
    reference = Path(native["episodes"][0]).read_bytes()
    count = struct.unpack_from("<4sII", reference)[2]
    for record_offset in range(12, 12 + count * RECORD_SIZE, RECORD_SIZE):
        mask_offset = record_offset + struct.calcsize("<4sII444i")
        policy_offset = mask_offset + 4846
        mask = reference[mask_offset:policy_offset]
        if any(mask[1:]):
            break
    else:
        pytest.fail("The fixed deck must offer a play besides End Turn")
    play_action = next(index for index, legal in enumerate(mask) if index and legal)
    decisions = []

    for preferred_action in (0, play_action):
        model = PolicyValueNetwork()
        with torch.no_grad():
            for parameter in model.parameters():
                parameter.zero_()
            policy_bias = dict(model.named_parameters())["policy.bias"]
            policy_bias[0] = 10  # End turns when the preferred play is unavailable.
            policy_bias[preferred_action] = 20
        best = tmp_path / f"best-{preferred_action}.pt"
        model.save_weights(best)
        name = f"policy-{preferred_action}"
        run_iteration(
            write_config(tmp_path, name, best_model=str(best), training_steps=1)
        )

        manifest = read_manifest(tmp_path, name)
        episode = Path(manifest["episodes"][0]).read_bytes()
        target = struct.unpack_from("<4846f", episode, policy_offset)
        # Two simulations produce one action visit, determined by the model prior.
        assert target[preferred_action] == 1.0
        decisions.append(episode[record_offset:policy_offset])

    assert decisions[0] == decisions[1]  # Same observation and legal actions.

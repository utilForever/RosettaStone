# Copyright (c) 2026 Chris Ohk

import json
import os
import subprocess
from pathlib import Path

import pytest

if "ROSETTA_RL_CLI" not in os.environ:
    pytest.skip("Run the RosettaRLArena CTest", allow_module_level=True)

import torch
from pyRosetta import supported_deck_manifest
from pyRosettaRL import (
    PolicyValueNetwork,
    run_agent_comparison,
    run_arena_evaluation,
    run_training_iteration,
)
from replay_fixture import fnv1a64
from torch_fixture import unchanged_torch_state

MAGE = "fixed_deck_mirror_v1"
WARRIOR = "wild_warrior_minions_v1"


def write_config(root, **changes):
    config = {
        "seeds": [{"game_seed": 1082, "search_seed": 42}],
        "simulations": 2,
        "max_depth": 1,
        **changes,
    }
    path = root / "arena.json"
    path.write_text(json.dumps(config), encoding="utf-8")
    return path


def native_report(path):
    native = subprocess.run(
        [os.environ["ROSETTA_RL_CLI"], "arena", path],
        check=True,
        capture_output=True,
        encoding="utf-8",
    )
    return json.loads(native.stdout)


def test_compare_uses_one_validation_schedule_and_actual_training_cost(tmp_path):
    path = tmp_path / "비교.json"

    def write(**settings):
        path.write_text(json.dumps(settings), encoding="utf-8")
        return path

    def train(name, best=None):
        config = write(
            suite="training_v1",
            output_dir=name,
            best_model=best,
            simulations=2,
            max_depth=1,
            batch_size=4,
            replay_capacity=1,
        )
        manifest = run_training_iteration(config, "cpp")
        return json.loads(Path(manifest).read_text(encoding="utf-8"))

    first = train("first")
    second = train("second", first["candidate"])
    settings = {
        "suite": "validation_v1",
        "candidate_manifest": "second/manifest.json",
        "previous_manifests": ["first/manifest.json"],
    }
    for change in (
        {"suite": "final_v1"},
        {"simulations": 2},
        {"previous_manifests": ["second/manifest.json"]},
        {"incumbent": None},
    ):
        with pytest.raises(RuntimeError):
            run_agent_comparison(write(**{**settings, **change}))

    # This fails after loading both weight files from the resumed iteration.
    with (
        unchanged_torch_state(),
        pytest.raises(RuntimeError, match="previous_manifests"),
    ):
        run_agent_comparison(write(**{**settings, "previous_manifests": []}))

    # The checksummed starting weights of a resumed run are a trained model.
    mislabeled = {**second, "config": {**second["config"], "best_model": None}}
    manifest = "second/mislabeled.json"
    (tmp_path / manifest).write_text(json.dumps(mislabeled), encoding="utf-8")
    with unchanged_torch_state(), pytest.raises(RuntimeError, match="training_seed"):
        run_agent_comparison(write(suite="validation_v1", candidate_manifest=manifest))

    # Valid Torch archives can still be the wrong weights for this run.
    for run, key, replacement in (
        (first, "initial_model", first["candidate"]),
        (second, "candidate", first["candidate"]),
    ):
        weights = Path(run[key])
        saved = weights.read_bytes()
        assert run["weight_checksums"][key] == fnv1a64(saved)
        weights.write_bytes(Path(replacement).read_bytes())
        with pytest.raises(RuntimeError, match=f"{key} weight checksum"):
            run_agent_comparison(write(**settings))
        weights.write_bytes(saved)

    # Even a valid checksum does not establish the parent relationship.
    checkpoint = Path(first["candidate"])
    original = checkpoint.read_bytes()
    checkpoint.write_bytes(Path(first["initial_model"]).read_bytes())
    changed = {
        **first,
        "weight_checksums": {
            **first["weight_checksums"],
            "candidate": first["weight_checksums"]["initial_model"],
        },
    }
    parent = tmp_path / "first/manifest.json"
    parent.write_text(json.dumps(changed), encoding="utf-8")
    with pytest.raises(RuntimeError, match="starting weights"):
        run_agent_comparison(write(**settings))
    parent.write_text(json.dumps(first), encoding="utf-8")
    checkpoint.write_bytes(original)

    with unchanged_torch_state():
        report = json.loads(run_agent_comparison(write(**settings)))
    assert checkpoint.read_bytes() == original
    assert report["format_version"] == 1
    assert report["root_noise"] is False and report["temperature"] == 0
    validation = report["suite_manifest"]["validation_v1"]["settings"]
    assert all(report["config"][k] == v for k, v in validation.items())
    agents = report["agents"]
    assert agents["initialized"]["weights"] == first["initial_model"]
    assert agents["uniform_policy_v1"]["weights"] is None
    for name, run in (("previous_1", first), ("trained", second)):
        assert agents[name]["weights"] == run["candidate"]
        assert agents[name]["config"] == run["config"]
        assert agents[name]["compute"] == run["compute"]
        assert run["compute"]["environment_interactions"] > run["replay_size"]

    rows = report["comparisons"]
    baseline = native_report(
        write(suite="validation_v1", candidate=second["candidate"])
    )
    assert [(r["effect"], r["candidate"], r["incumbent"]) for r in rows] == [
        ("initialization", "initialized", "uniform_policy_v1"),
        ("search", "initialized", "initialized"),
        ("search", "trained", "trained"),
        ("learning", "trained", "initialized"),
        ("baseline", "trained", "uniform_policy_v1"),
        ("checkpoint", "trained", "previous_1"),
        ("baseline", "previous_1", "uniform_policy_v1"),
    ]
    assert rows[4]["games"] == baseline["games"]
    assert report["elapsed_seconds"] >= sum(
        r["compute"]["elapsed_seconds"] for r in rows
    )
    for row in rows:
        games = row["games"]
        for game, reference in zip(games, baseline["games"], strict=True):
            assert game["provenance"] == reference["provenance"]
            assert game["candidate_seat"] == reference["candidate_seat"]
        assert row["wins"] + row["draws"] + row["losses"] == len(games)
        assert row["score"] == (row["wins"] + row["draws"] / 2) / len(games)
        cost = row["compute"]
        decisions = sum(game["decisions"] for game in games)
        assert cost["environment_interactions"] == decisions
        assert (
            cost["candidate"]["decisions"] + cost["incumbent"]["decisions"] == decisions
        )
        for role in ("candidate", "incumbent"):
            stats = cost[role]
            greedy = row["effect"] == "search" and role == "incumbent"
            budget = 0 if greedy else validation["simulations"]
            assert stats["mode"] == ("greedy_policy" if greedy else "mcts")
            assert stats["simulations_per_decision"] == budget
            assert stats["simulations"] == budget * stats["decisions"]
            assert 0 < stats["decision_seconds"] <= cost["elapsed_seconds"]
            assert stats["mean_decision_ms"] == pytest.approx(
                1000 * stats["decision_seconds"] / stats["decisions"]
            )


def test_final_suite_reproduces_held_out_matchup(tmp_path):
    path = tmp_path / "final.json"
    path.write_text(
        json.dumps({"suite": "final_v1", "exploration": 1}), encoding="utf-8"
    )
    report = json.loads(run_arena_evaluation(path))
    assert isinstance(report["config"]["exploration"], float)
    path.write_text(json.dumps({"suite": "final_v1"}), encoding="utf-8")
    assert native_report(path) == report
    final = report["suite_manifest"]["final_v1"]
    assert report["config"] == {
        "suite": "final_v1",
        "candidate": None,
        **final["settings"],
    }
    assert report["config"]["incumbent"] is None
    mage = supported_deck_manifest(MAGE)
    warrior = supported_deck_manifest(WARRIOR)
    assert set(warrior.deck.card_ids()) - set(mage.deck.card_ids()) == set(
        final["unseen_card_ids"]
    )
    games = report["games"]
    for seed, first, second in zip(
        final["settings"]["seeds"], games[::2], games[1::2], strict=True
    ):
        assert (first["candidate_seat"], second["candidate_seat"]) == (1, 2)
        assert first["provenance"] == second["provenance"]
        game = first["provenance"]
        assert all(game[key] == value for key, value in seed.items())
        assert (game["player1"]["id"], game["player2"]["id"]) == (MAGE, WARRIOR)


def test_final_suite_rejects_overrides(tmp_path):
    path = tmp_path / "final.json"
    manifest = Path(__file__).resolve().parents[2] / "Resources/RLSuites/v1.json"
    suites = json.loads(manifest.read_text(encoding="utf-8"))
    seeds = suites["final_v1"]["settings"]["seeds"]
    seeds[0]["game_seed"] = float(seeds[0]["game_seed"])
    for change in (
        {"suite": "training_v1"},
        {"suite": "final_v2"},
        {"seeds": [{"game_seed": 51000, "search_seed": 52000}]},
        {"seeds": seeds},
        {"matchup": {"player1": MAGE, "player2": MAGE}},
        {"simulations": 2},
        {"simulations": 4.0},
        {"exploration": 1.5},
        {"exploration": True},
        {"exploration": "1"},
        {"start_player": 2},
        {"incumbent": "best.pt"},
    ):
        path.write_text(json.dumps({"suite": "final_v1", **change}), encoding="utf-8")
        with pytest.raises(RuntimeError, match="suite"):
            run_arena_evaluation(path)


def test_model_arena_matches_native_uniform_and_repeats(tmp_path):
    model = PolicyValueNetwork()
    with torch.no_grad():
        for parameter in model.parameters():
            parameter.zero_()
    weights = tmp_path / "가중치.pt"
    model.save_weights(weights)
    original = weights.read_bytes()

    baseline = json.loads(run_arena_evaluation(write_config(tmp_path, matchup=None)))
    assert baseline["fixture"] == MAGE
    assert "matchup" not in baseline["config"]
    for incumbent in (None, weights.name):
        path = write_config(tmp_path, candidate=weights.name, incumbent=incumbent)
        previous_dtype = torch.get_default_dtype()
        try:
            torch.set_default_dtype(torch.float64)
            report = json.loads(run_arena_evaluation(path))
            assert torch.get_default_dtype() == torch.float64
        finally:
            torch.set_default_dtype(previous_dtype)

        assert native_report(path) == report
        assert json.loads(run_arena_evaluation(path)) == report
        assert report["games"] == baseline["games"]
        assert (report["wins"], report["draws"], report["losses"], report["score"]) == (
            1,
            0,
            1,
            0.5,
        )
        assert Path(report["config"]["candidate"]) == weights.resolve()
        if incumbent:
            assert Path(report["config"]["incumbent"]) == weights.resolve()
        else:
            assert report["config"]["incumbent"] is None
        assert weights.read_bytes() == original


@pytest.mark.parametrize("player1", [MAGE, WARRIOR])
@pytest.mark.parametrize("player2", [MAGE, WARRIOR])
@pytest.mark.parametrize("starter", [1, 2])
def test_loaded_incumbent_policy_changes_arena_games(
    tmp_path, player1, player2, starter
):
    model = PolicyValueNetwork()
    with torch.no_grad():
        for parameter in model.parameters():
            parameter.zero_()
        policy = dict(model.named_parameters())["policy.bias"]
        policy[0] = 10
        # Policy v1: Hero Power targeting the opposing hero.
        policy[1 + 10 * 17 * 7 * 4 + 8 * 8 + 9] = 20
    weights = tmp_path / "hero-power.pt"
    model.save_weights(weights)
    matchup = {"player1": player1, "player2": player2}
    path = write_config(
        tmp_path, incumbent=weights.name, matchup=matchup, start_player=starter
    )
    paired = json.loads(run_arena_evaluation(path))
    assert native_report(path) == paired
    assert paired["config"]["matchup"] == matchup
    assert paired["fixture"] == (
        player1 if player1 == player2 else "fixed_deck_matchup_v1"
    )
    # The incumbent wins with Mage's targeted power. With Warrior both pass,
    # so the starting player wins on fatigue.
    first, second = paired["games"]
    assert (first["candidate_seat"], second["candidate_seat"]) == (1, 2)
    provenance = first["provenance"]
    assert provenance == second["provenance"]
    assert provenance["sampling"] is None
    assert provenance["start_player"] == starter
    for seat, deck in matchup.items():
        assert provenance[seat] == {
            "id": deck,
            "fingerprint": supported_deck_manifest(deck).fingerprint(),
        }
    assert first["outcome"] == (
        "win" if starter == 1 and player2 == WARRIOR else "loss"
    )
    assert second["outcome"] == (
        "win" if starter == 2 and player1 == WARRIOR else "loss"
    )
    wins = sum(game["outcome"] == "win" for game in paired["games"])
    assert (paired["wins"], paired["draws"], paired["losses"]) == (wins, 0, 2 - wins)
    assert paired["score"] == wins / 2


def test_sampled_arena_keeps_one_matchup_per_seed_pair(tmp_path):
    sampling = {"seed": 37, "deck_ids": [WARRIOR, MAGE], "allow_mirrors": False}
    seeds = [{"game_seed": 1081 + i, "search_seed": 42 + i} for i in range(2)]
    path = write_config(
        tmp_path, matchup_sampling=sampling, seeds=seeds, start_player=2
    )
    report = json.loads(run_arena_evaluation(path))
    assert native_report(path) == report
    assert report["format_version"] == 2
    assert report["fixture"] == "sampled_matchup_v1"
    assert report["config"]["matchup_sampling"] == sampling
    assert len(report["games"]) == 2 * len(seeds)
    fingerprints = {
        deck: supported_deck_manifest(deck).fingerprint()
        for deck in sampling["deck_ids"]
    }
    for index, seed in enumerate(seeds):
        first, second = report["games"][2 * index : 2 * index + 2]
        assert (first["candidate_seat"], second["candidate_seat"]) == (1, 2)
        provenance = first["provenance"]
        assert provenance == second["provenance"]
        assert provenance["version"] == 1
        assert provenance["start_player"] == 2
        assert provenance["sampling"] == {**sampling, "index": index}
        for key, value in seed.items():
            assert provenance[key] == first[key] == second[key] == value
        decks = (provenance["player1"], provenance["player2"])
        assert {deck["id"]: deck["fingerprint"] for deck in decks} == fingerprints


def test_arena_preserves_cpu_autocast_on_success_and_failure(tmp_path):
    model = PolicyValueNetwork()
    with torch.no_grad():
        for parameter in model.parameters():
            parameter.zero_()
        policy = dict(model.named_parameters())["policy.bias"]
        policy[0] = 1
        # BF16 rounds this hero-power preference into an End Turn tie.
        policy[1 + 10 * 17 * 7 * 4 + 8 * 8 + 9] = 1.001
    weights = tmp_path / "candidate.pt"
    model.save_weights(weights)
    path = write_config(tmp_path, candidate=weights.name)

    previous_enabled = torch.is_autocast_enabled("cpu")
    previous_dtype = torch.get_autocast_dtype("cpu")
    with torch.autocast("cpu", enabled=False):
        expected = run_arena_evaluation(path)
        assert not torch.is_autocast_enabled("cpu")
    assert json.loads(expected)["score"] == 1

    with torch.autocast("cpu", dtype=torch.bfloat16):
        assert run_arena_evaluation(path) == expected
        assert torch.is_autocast_enabled("cpu")
        assert torch.get_autocast_dtype("cpu") == torch.bfloat16

        # Finite weights that overflow during inference exercise guard unwinding.
        with torch.no_grad():
            parameters = dict(model.named_parameters())
            parameters["shared.bias"].fill_(torch.finfo(torch.float32).max)
            parameters["policy.weight"].fill_(2)
        model.save_weights(weights)
        with pytest.raises(RuntimeError, match="Model produced non-finite logits"):
            run_arena_evaluation(path)
        assert torch.is_autocast_enabled("cpu")
        assert torch.get_autocast_dtype("cpu") == torch.bfloat16

    assert torch.is_autocast_enabled("cpu") == previous_enabled
    assert torch.get_autocast_dtype("cpu") == previous_dtype


@pytest.mark.parametrize(
    "changes",
    [
        {"seeds": []},
        {"start_player": True},
        {"max_decisions": 1},
        {"root_noise_fraction": 0.25},
        {"incumbent": "missing.pt"},
        {"exploration": True},
        {"exploration": "1"},
        {"candidate": ""},
        {"candidate": False},
        {"seeds": [{"game_seed": True, "search_seed": 42}]},
        {"matchup": MAGE},
        {"matchup": {"player1": MAGE, "player2": WARRIOR, "extra": 1}},
        {"matchup_sampling": {"seed": -1}},
        {"matchup_sampling": {"seed": 1, "index": 0}},
        {"matchup_sampling": {"seed": 1, "deck_ids": [MAGE], "allow_mirrors": False}},
        {
            "matchup": {"player1": MAGE, "player2": WARRIOR},
            "matchup_sampling": {"seed": 1},
        },
    ],
)
def test_arena_rejects_invalid_or_incomplete_runs(tmp_path, changes):
    path = write_config(tmp_path, **changes)
    with pytest.raises((ValueError, RuntimeError)):
        run_arena_evaluation(path)
    assert list(tmp_path.iterdir()) == [path]


def test_arena_rejects_unknown_deck_before_changing_threads(tmp_path):
    matchup = {"player1": MAGE, "player2": "missing"}
    path = write_config(tmp_path, matchup=matchup)
    original_threads = torch.get_num_threads()
    try:
        torch.set_num_threads(2)
        threads = torch.get_num_threads()
        with pytest.raises(ValueError, match="Unknown supported deck ID"):
            run_arena_evaluation(path)
        assert torch.get_num_threads() == threads
    finally:
        torch.set_num_threads(original_threads)

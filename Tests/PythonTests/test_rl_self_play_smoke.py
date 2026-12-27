# Copyright (c) 2026 Chris Ohk

import json
import os
import struct
import subprocess

import pytest

if "ROSETTA_RL_SELF_PLAY_SMOKE" not in os.environ:
    pytest.skip("Run the RosettaRLSelfPlaySmoke CTest", allow_module_level=True)

import torch
from pyRosetta import SelfPlayReplay, deserialize_self_play_sample
from pyRosettaRL import PolicyValueNetwork, load_training_batch
from rosetta_rl_trainer import train


def test_complete_mirror_episode_reaches_both_trainers(tmp_path):
    episode_path = tmp_path / "episode.rsep"
    batch_path = tmp_path / "batch.rsbt"
    reference_path = tmp_path / "reference.pt"
    subprocess.run(
        [
            os.environ["ROSETTA_RL_SELF_PLAY_SMOKE"],
            episode_path,
            batch_path,
            reference_path,
        ],
        check=True,
    )

    episode = episode_path.read_bytes()
    magic, version, count = struct.unpack_from("<4sII", episode)
    assert (magic, version) == (b"RSEP", 3)
    assert 0 < count <= 100
    replay = SelfPlayReplay(count)
    provenance = replay.append_episode(episode)
    assert len(replay) == count
    batch_bytes = replay.sample_batch(16, 1080)
    assert batch_bytes == batch_path.read_bytes()

    size = struct.calcsize("<4sII444i4846s4846ff")
    end = 12 + count * size
    mage = {"id": "fixed_deck_mirror_v1", "fingerprint": "fnv1a64:062677ca83ef7642"}
    assert (
        provenance
        == json.loads(episode[end:-8])
        == {
            "version": 1,
            "game_seed": 1080,
            "search_seed": 42,
            "start_player": 1,
            "player1": mage,
            "player2": mage,
            "sampling": None,
        }
    )
    episode_records = {episode[i : i + size] for i in range(12, end, size)}
    rows = [batch_bytes[i : i + size] for i in range(12, len(batch_bytes), size)]
    assert len(rows) == 16
    assert all(row in episode_records for row in rows)

    batch = load_training_batch(batch_path)
    reference = torch.jit.load(str(reference_path), map_location="cpu")
    for actual, expected in zip(
        batch,
        (reference.observations, reference.policy, reference.outcomes),
        strict=True,
    ):
        torch.testing.assert_close(actual, expected, rtol=0, atol=0)

    decoded = [deserialize_self_play_sample(row) for row in rows]
    assert batch[0].tolist() == [row[0] for row in decoded]
    assert batch[1].tolist() == [row[2] for row in decoded]
    assert batch[2].tolist() == [row[3] for row in decoded]
    assert set(batch[2].tolist()) == {-1, 1}

    checkpoint = tmp_path / "trained.pt"
    losses = train(PolicyValueNetwork(), [batch], checkpoint)
    assert checkpoint.is_file()
    assert torch.isfinite(torch.tensor(losses)).all()

    # Whole missing records must also fail, even when the remaining RSSP rows are valid.
    for invalid in (batch_bytes[:-1], batch_bytes[:-size], batch_bytes + b"x"):
        batch_path.write_bytes(invalid)
        with pytest.raises(ValueError):
            load_training_batch(batch_path)

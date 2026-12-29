# Copyright (c) 2026 Chris Ohk

import struct

import pytest

from pyRosetta import SelfPlayReplay, deserialize_self_play_sample, sample_matchup
from replay_fixture import GOLDEN, HEADER, MAGE, PROVENANCE, WARRIOR, episode


def test_sampled_provenance_round_trip_and_validation():
    settings = PROVENANCE["sampling"]
    assert sample_matchup(**settings) == (MAGE, WARRIOR)
    with pytest.raises(TypeError):
        sample_matchup([MAGE, WARRIOR], 1132, 0, allow_mirrors=1)
    replay = SelfPlayReplay(1)
    assert replay.append_episode(episode(1)) == PROVENANCE
    before = replay.sample_batch(1, 42)
    for change in (
        {"version": 2},
        {"version": 1.0},
        {"game_seed": -1},
        {"start_player": 0},
        {"player1": {**PROVENANCE["player1"], "fingerprint": "stale"}},
        {"sampling": {**settings, "index": 2}},  # This index selects a mirror.
        {"sampling": {**settings, "index": False}},
        {"sampling": {**settings, "seed": True}},
        {"sampling": {**settings, "seed": 2**32}},
        {"sampling": {**settings, "deck_ids": [WARRIOR, MAGE]}},
    ):
        with pytest.raises(ValueError):
            replay.append_episode(episode(2, provenance={**PROVENANCE, **change}))
        assert replay.sample_batch(1, 42) == before


def test_training_suite_marker_requires_matching_versions():
    replay = SelfPlayReplay(1)
    tagged = {**PROVENANCE, "version": 2, "training_suite": "training_v1"}
    assert replay.append_episode(episode(1, provenance=tagged, version=4)) == tagged
    before = replay.sample_batch(1, 42)
    for version, provenance in (
        (3, tagged),
        (4, PROVENANCE),
        (4, {**tagged, "version": 1}),
        (4, {**PROVENANCE, "version": 2}),
        (4, {**tagged, "training_suite": ""}),
        (4, {**tagged, "training_suite": True}),
    ):
        with pytest.raises(ValueError):
            replay.append_episode(episode(2, provenance=provenance, version=version))
        assert replay.sample_batch(1, 42) == before


def test_rejects_transplanted_episode_provenance_atomically():
    replay = SelfPlayReplay(1)
    first = episode(1)
    second = episode(2, provenance={**PROVENANCE, "game_seed": 1082})
    replay.append_episode(first)
    replay.append_episode(second)
    before = replay.sample_batch(1, 42)
    offset = HEADER.size + len(GOLDEN.read_bytes())
    with pytest.raises(ValueError, match="checksum"):
        replay.append_episode(first[:offset] + second[offset:])
    with pytest.raises(ValueError, match="checksum"):
        replay.append_episode(first.replace(b'"game_seed":1081', b'"game_seed":1082'))
    assert replay.sample_batch(1, 42) == before


def sample_records(batch):
    magic, version, count = HEADER.unpack_from(batch)
    assert (magic, version) == (b"RSBT", 1)
    size = len(GOLDEN.read_bytes())
    assert len(batch) == HEADER.size + count * size
    return [
        batch[offset : offset + size] for offset in range(HEADER.size, len(batch), size)
    ]


def test_capacity_eviction_sampling_and_schema():
    with pytest.raises(ValueError):
        SelfPlayReplay(0)
    replay = SelfPlayReplay(3)
    assert replay.capacity == 3
    assert len(replay) == 0
    with pytest.raises(ValueError):
        replay.sample_batch(1, 1080)

    for turns, expected in [
        ((1, 2), {1, 2}),
        ((3, 4), {2, 3, 4}),
        ((5, 6, 7, 8), {6, 7, 8}),
    ]:
        replay.append_episode(episode(*turns))
        assert len(replay) == len(expected)
        records = sample_records(replay.sample_batch(64, 1080))
        assert {deserialize_self_play_sample(row)[0][1] for row in records} == expected
        assert all(
            struct.unpack_from("<4sIII", row) == (b"RSSP", 1, 1, 1) for row in records
        )

    batch = replay.sample_batch(16, 42)
    assert batch == replay.sample_batch(16, 42)
    assert batch != replay.sample_batch(16, 43)
    assert len(sample_records(batch)) == 16
    with pytest.raises(ValueError):
        replay.sample_batch(0, 42)


@pytest.mark.parametrize(
    "corruption",
    [
        "header",
        "partial_record",
        "missing_record",
        "trailing",
        "empty",
        "checksum",
        "version",
        "sample_version",
        "policy_version",
        "observation_version",
        "last_record",
        "evicted_record",
        "batch",
    ],
)
def test_invalid_or_interrupted_append_is_atomic(corruption):
    replay = SelfPlayReplay(1)
    replay.append_episode(episode(1))
    before = replay.sample_batch(8, 42)
    data = bytearray(episode(2, 3))
    size = len(GOLDEN.read_bytes())
    if corruption == "header":
        data = data[:8]
    elif corruption == "partial_record":
        data = data[: HEADER.size + 2 * size - 1]
    elif corruption == "missing_record":
        data = data[: HEADER.size + size]
    elif corruption == "trailing":
        data += b"x"
    elif corruption == "empty":
        data = bytearray(HEADER.pack(b"RSEP", 3, 0))
    elif corruption == "checksum":
        data[-1] ^= 1
    elif corruption == "version":
        data[4] = 1
    elif corruption in {"sample_version", "policy_version", "observation_version"}:
        offset = {"sample_version": 4, "policy_version": 8, "observation_version": 12}
        data[HEADER.size + offset[corruption]] = 2
    elif corruption == "last_record":
        data[HEADER.size + size] = 0
    elif corruption == "evicted_record":
        data[HEADER.size] = 0
    elif corruption == "batch":
        data = before

    with pytest.raises(ValueError):
        replay.append_episode(bytes(data))
    assert len(replay) == 1
    assert replay.sample_batch(8, 42) == before

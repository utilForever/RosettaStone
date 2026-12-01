# Copyright (c) 2026 Chris Ohk

import struct
from pathlib import Path

import pytest

from pyRosetta import SelfPlayReplay, deserialize_self_play_sample


GOLDEN = (
    Path(__file__).resolve().parents[2] / "Resources/SchemaGolden/v1/self-play.rssp"
)
HEADER = struct.Struct("<4sII")


def episode(*turns):
    records = []
    for turn in turns:
        record = bytearray(GOLDEN.read_bytes())
        struct.pack_into("<i", record, 16, turn)
        records.append(record)
    return HEADER.pack(b"RSEP", 1, len(records)) + b"".join(records)


def sample_records(batch):
    magic, version, count = HEADER.unpack_from(batch)
    assert (magic, version) == (b"RSBT", 1)
    size = len(GOLDEN.read_bytes())
    assert len(batch) == HEADER.size + count * size
    return [
        batch[offset:offset + size]
        for offset in range(HEADER.size, len(batch), size)
    ]


def test_capacity_eviction_sampling_and_schema():
    with pytest.raises(ValueError):
        SelfPlayReplay(0)
    replay = SelfPlayReplay(3)
    assert replay.capacity == 3
    assert len(replay) == 0
    with pytest.raises(ValueError):
        replay.sample_batch(1, 1080)

    for turns, expected in [((1, 2), {1, 2}), ((3, 4), {2, 3, 4}),
                            ((5, 6, 7, 8), {6, 7, 8})]:
        replay.append_episode(episode(*turns))
        assert len(replay) == len(expected)
        records = sample_records(replay.sample_batch(64, 1080))
        assert {deserialize_self_play_sample(row)[0][1] for row in records} == expected
        assert all(struct.unpack_from("<4sIII", row) == (b"RSSP", 1, 1, 1)
                   for row in records)

    batch = replay.sample_batch(16, 42)
    assert batch == replay.sample_batch(16, 42)
    assert batch != replay.sample_batch(16, 43)
    assert len(sample_records(batch)) == 16
    with pytest.raises(ValueError):
        replay.sample_batch(0, 42)


@pytest.mark.parametrize("corruption", [
    "header", "partial_record", "missing_record", "trailing", "empty",
    "version", "sample_version", "policy_version", "observation_version",
    "last_record", "evicted_record", "batch",
])
def test_invalid_or_interrupted_append_is_atomic(corruption):
    replay = SelfPlayReplay(1)
    replay.append_episode(episode(1))
    before = replay.sample_batch(8, 42)
    data = bytearray(episode(2, 3))
    size = len(GOLDEN.read_bytes())
    if corruption == "header":
        data = data[:8]
    elif corruption == "partial_record":
        data = data[:-1]
    elif corruption == "missing_record":
        data = data[:-size]
    elif corruption == "trailing":
        data += b"x"
    elif corruption == "empty":
        data = bytearray(HEADER.pack(b"RSEP", 1, 0))
    elif corruption == "version":
        data[4] = 2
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

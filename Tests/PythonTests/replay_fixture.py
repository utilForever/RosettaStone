# Copyright (c) 2026 Chris Ohk

import json
import struct
from pathlib import Path

GOLDEN = (
    Path(__file__).resolve().parents[2] / "Resources/SchemaGolden/v1/self-play.rssp"
)
HEADER = struct.Struct("<4sII")
MAGE = "fixed_deck_mirror_v1"
WARRIOR = "wild_warrior_minions_v1"
PROVENANCE = {
    "version": 1,
    "game_seed": 1081,
    "search_seed": 42,
    "start_player": 1,
    "player1": {"id": MAGE, "fingerprint": "fnv1a64:062677ca83ef7642"},
    "player2": {"id": WARRIOR, "fingerprint": "fnv1a64:c54e787a7c3eea3a"},
    "sampling": {
        "deck_ids": [MAGE, WARRIOR],
        "seed": 1132,
        "index": 0,
        "allow_mirrors": True,
    },
}


def fnv1a64(data):
    checksum = 14695981039346656037
    for byte in data:
        checksum = ((checksum ^ byte) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return checksum


def episode(*turns, provenance=PROVENANCE, version=3):
    records = []
    for turn in turns:
        record = bytearray(GOLDEN.read_bytes())
        struct.pack_into("<i", record, 16, turn)
        records.append(record)
    trailer = json.dumps(provenance, sort_keys=True, separators=(",", ":")).encode()
    data = HEADER.pack(b"RSEP", version, len(records)) + b"".join(records) + trailer
    return data + struct.pack("<Q", fnv1a64(data))

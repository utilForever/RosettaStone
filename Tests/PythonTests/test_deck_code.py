"""
Copyright (c) 2019 Chris Ohk, Youngjoong Kim, SeungHyun Jeon

We are making my contributions/submissions to this project solely in our
personal capacity and are not conveying any rights to any intellectual
property of any third parties.
"""

import pyRosetta
import pytest


@pytest.mark.parametrize("code", [
    "AAEBAbsCAAAA",  # Fireball
    "AAEBAaOjAwAAAA==",  # Adventure boss DALA_BOSS_03h
    "AAEBAdzxBAAAAA==",  # Non-collectible skin HERO_03r
    "AAEBAZvTAgAAAA==",  # Frost Lich Jaina
])
def test_rejects_invalid_starting_heroes(code):
    with pytest.raises(RuntimeError, match="Invalid hero"):
        pyRosetta.DeckCode.decode(code)


def test_accepts_hero_skin_and_full_single_copy_group():
    # Medivh (HERO_08a) with 39 distinct Legacy cards and Prince Renathal.
    deck = pyRosetta.DeckCode.decode(
        "AAEBAY0WKClDTVqEAZ0BrwG/AdgBgQKcAqECtAK7AtMChQOLA50DvQO/A/AD/gOL"
        "BI0EkgSrBLQExgTLBOAE7gT7BIgFlgWeBaAFyAXgBeMFl+8EAAA="
    )
    assert deck.deck_class() == pyRosetta.CardClass.MAGE
    assert deck.unique_num_of_cards() == pyRosetta.MAX_EDITABLE_DECK_SIZE == 40
    assert deck.validate_construction() is None


@pytest.mark.parametrize("code,error", [
    # A group size of 2^31 used to skip directly to 15 pairs.
    ("AAEBAf0EgICAgAgPvwGIBdgB2QrjBZ4J9Qxa+wTaCpYNlw3uBLsC7AcA", "varint out of range"),
    ("AAEBAf0EgICAgIAA", "varint out of range"),  # Six-byte varint
    ("AAEBAf0EgA==", "Unexpected EOF while reading varint"),
    ("AAEBAf0E/////wcAAA==", "Invalid deck card group size"),  # 2^31 - 1
    ("AAEBAf0EKQ==", "Invalid deck card group size"),  # 41 singles
    ("AAEBAf0EAbsCFA==", "Invalid deck card group size"),  # One single, then 20 pairs
    ("AAEBAf0EAAG7Aic=", "Invalid deck card group size"),  # One pair, then 39 entries
])
def test_rejects_invalid_group_sizes(code, error):
    with pytest.raises(RuntimeError, match=error):
        pyRosetta.DeckCode.decode(code)


@pytest.mark.parametrize("code", [
    "AAEBAf0EAAABuwIA",  # Zero Fireballs
    "AAEBAf0EAAABuwID",  # Three Fireballs
    "AAEBAf0EAbsCAbsCAA==",  # Three copies across separate entries
    "AAEBAf0EAbMBD78BiAXYAdkK4wWeCfUMWvsE2gqWDZcN7gS7AuwHAA==",  # 31 cards
    "AAEBAf0EAZEDAAA=",  # Warrior card in a Mage deck
    "AAEBAf0EAq2KA7MBAAA=",  # Whizbang plus another card
])
def test_rejects_invalid_additions(code):
    with pytest.raises(RuntimeError, match="Invalid deck card count or class"):
        pyRosetta.DeckCode.decode(code)


@pytest.mark.parametrize("code,card_id", [
    ("AAEBAb+RAwGtigMAAA==", "BOT_914"),
    ("AAEBAYO9AwHvtQMAAA==", "DAL_800"),
])
def test_decodes_preset_decks(code, card_id):
    deck = pyRosetta.DeckCode.decode(code)
    assert deck.deck_class() == pyRosetta.CardClass.WHIZBANG
    assert deck.validate_construction() is None
    assert deck.required_size() == 1
    assert [card.id for card in deck.cards()] == [card_id]


def test_rejects_conflicting_deck_sizes():
    with pytest.raises(RuntimeError, match="Conflicting deck size"):
        pyRosetta.DeckCode.decode("AAEBAf0EApfvBK2KAwAA")


def test_decodes_prince_renathal_in_last_group():
    # The first two groups contain 39 cards. REV_018 is the final entry.
    deck = pyRosetta.DeckCode.decode(
        "AAEBAf0EAUMTKVqzAb8B2AGhArsC7gT7BIgF4wXsB54J2QraCvkK9QyWDZcNAZfvBAE="
    )
    assert deck.num_of_cards() == 40
    assert deck.num_card_in_deck("REV_018") == 1
    assert len(deck.cards()) == 40
    assert deck.cards()[-1].id == "REV_018"
    assert deck.validate_construction() is None


def test_decode():
    with pytest.raises(RuntimeError):
        pyRosetta.DeckCode.decode("AAECAR8I")
    with pytest.raises(RuntimeError):
        pyRosetta.DeckCode.decode(
            "AQECAR8IxwOHBMkErgaggAOnggObhQPWmQMLngGoArUDxQj+DJjwAu/xAvWJA+aWA/mWA76YAwA="
        )
    with pytest.raises(RuntimeError):
        pyRosetta.DeckCode.decode(
            "AAICAR8IxwOHBMkErgaggAOnggObhQPWmQMLngGoArUDxQj+DJjwAu/xAvWJA+aWA/mWA76YAwA="
        )
    with pytest.raises(RuntimeError):
        pyRosetta.DeckCode.decode(
            "AAESAR8IxwOHBMkErgaggAOnggObhQPWmQMLngGoArUDxQj+DJjwAu/xAvWJA+aWA/mWA76YAwA="
        )
    with pytest.raises(RuntimeError):
        pyRosetta.DeckCode.decode(
            "AAECAh8FCMcDhwTJBK4GoIADp4IDm4UD1pkDC54BqAK1A8UI/gyY8ALv8QL1iQPmlgP5lgO+mAMA"
        )
    with pytest.raises(RuntimeError):
        pyRosetta.DeckCode.decode(
            "AAECAQAIxwOHBMkErgaggAOnggObhQPWmQMLngGoArUDxQj+DJjwAu/xAvWJA+aWA/mWA76YAwA="
        )

    info = pyRosetta.DeckCode.decode(
        "AAECAR8IxwOHBMkErgaggAOnggObhQPWmQMLngGoArUDxQj+DJjwAu/xAvWJA+aWA/mWA76YAwA="
    )

    assert info.deck_class() == pyRosetta.CardClass.HUNTER
    assert info.num_of_cards() == 30
    assert info.num_card_in_deck("EX1_080") == 2
    assert info.num_card_in_deck("EX1_610") == 1
    assert info.num_card_in_deck("EX1_611") == 1
    assert info.num_card_in_deck("GIL_577") == 2
    assert info.num_card_in_deck("EX1_554") == 1
    assert info.num_card_in_deck("EX1_609") == 1
    assert info.num_card_in_deck("DAL_086") == 2
    assert info.num_card_in_deck("NEW1_031") == 2
    assert info.num_card_in_deck("EX1_617") == 2
    assert info.num_card_in_deck("EX1_536") == 2
    assert info.num_card_in_deck("EX1_539") == 2
    assert info.num_card_in_deck("TRL_530") == 2
    assert info.num_card_in_deck("DAL_558") == 1
    assert info.num_card_in_deck("GIL_622") == 2
    assert info.num_card_in_deck("DAL_371") == 2
    assert info.num_card_in_deck("BOT_573") == 1
    assert info.num_card_in_deck("BOT_548") == 1
    assert info.num_card_in_deck("DAL_378") == 2
    assert info.num_card_in_deck("TRL_065") == 1

    info2 = pyRosetta.DeckCode.decode(
        "AAECAR8IxwOHBMkErgaggAOnggObhQPWmQMAC54BAqgCArUDAsUIAv4MApjwAgLv8QIC9YkDAuaWAwL5lgMCvpgDAg=="
    )

    assert info2.deck_class() == pyRosetta.CardClass.HUNTER
    assert info2.num_of_cards() == 30
    assert info2.num_card_in_deck("EX1_080") == 2
    assert info2.num_card_in_deck("EX1_610") == 1
    assert info2.num_card_in_deck("EX1_611") == 1
    assert info2.num_card_in_deck("GIL_577") == 2
    assert info2.num_card_in_deck("EX1_554") == 1
    assert info2.num_card_in_deck("EX1_609") == 1
    assert info2.num_card_in_deck("DAL_086") == 2
    assert info2.num_card_in_deck("NEW1_031") == 2
    assert info2.num_card_in_deck("EX1_617") == 2
    assert info2.num_card_in_deck("EX1_536") == 2
    assert info2.num_card_in_deck("EX1_539") == 2
    assert info2.num_card_in_deck("TRL_530") == 2
    assert info2.num_card_in_deck("DAL_558") == 1
    assert info2.num_card_in_deck("GIL_622") == 2
    assert info2.num_card_in_deck("DAL_371") == 2
    assert info2.num_card_in_deck("BOT_573") == 1
    assert info2.num_card_in_deck("BOT_548") == 1
    assert info2.num_card_in_deck("DAL_378") == 2
    assert info2.num_card_in_deck("TRL_065") == 1

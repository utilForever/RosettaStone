"""
Copyright (c) 2019 Chris Ohk, Youngjoong Kim, SeungHyun Jeon

We are making my contributions/submissions to this project solely in our
personal capacity and are not conveying any rights to any intellectual
property of any third parties.
"""

import sys

import pyRosetta
import pytest


def test_constructors():
    deck1 = pyRosetta.Deck()

    assert deck1.deck_class() == pyRosetta.CardClass.INVALID
    assert deck1.num_of_cards() == 0
    assert deck1.cards() == []
    assert deck1.required_size() == 30

    deck2 = pyRosetta.Deck(pyRosetta.FormatType.STANDARD, pyRosetta.CardClass.MAGE)

    assert deck2.format_type() == pyRosetta.FormatType.STANDARD
    assert deck2.deck_class() == pyRosetta.CardClass.MAGE
    assert deck2.num_of_cards() == 0


def test_card_control():
    druid_cards = pyRosetta.Cards.find_card_by_class(pyRosetta.CardClass.DRUID)
    mage_cards = pyRosetta.Cards.find_card_by_class(pyRosetta.CardClass.MAGE)

    deck = pyRosetta.Deck(pyRosetta.FormatType.WILD, pyRosetta.CardClass.MAGE)
    assert deck.add_card(mage_cards[0].id, 1) is True
    assert deck.card(0)[1] == 1
    assert deck.add_card(mage_cards[0].id, 1) is True
    assert deck.card(0)[1] == 2
    assert deck.add_card(mage_cards[0].id, 1) is False
    assert deck.add_card(mage_cards[1].id, 3) is False
    assert deck.add_card(druid_cards[0].id, 1) is False

    assert deck.unique_num_of_cards() == 1
    assert deck.num_of_cards() == 2

    assert deck.card(0)[1] == 2
    assert deck.delete_card(mage_cards[0].id, 1) is True
    assert deck.card(0)[1] == 1
    assert deck.num_of_cards() == 1
    assert deck.delete_card(mage_cards[0].id, 4) is True
    assert deck.num_of_cards() == 0
    assert deck.unique_num_of_cards() == 0
    assert deck.delete_card(mage_cards[0].id, 1) is False
    assert deck.delete_card(druid_cards[0].id, 1) is False


def test_safe_editing_boundaries():
    deck = pyRosetta.Deck(pyRosetta.FormatType.WILD, pyRosetta.CardClass.MAGE)
    for card_id, count in [("", 1), ("missing_card", 1), ("CS2_029", 0),
                           ("CS2_029", 2 * sys.maxsize + 1), ("EX1_561", 2),
                           ("CFM_321", 1)]:
        assert not deck.add_card(card_id, count)
    assert deck.num_of_cards() == 0
    assert deck.card_ids() == []
    with pytest.raises(IndexError):
        deck.card(0)
    with pytest.raises(TypeError):
        deck.add_card("CS2_029", -1)

    deck = pyRosetta.supported_deck_manifest("fixed_deck_mirror_v1").deck
    original = deck.card_ids()
    assert not deck.add_card("CS2_168", 1)
    assert not deck.add_card("CS2_029", 0)
    assert not deck.delete_card("CS2_029", 0)
    assert not deck.delete_card("missing_card", 1)
    assert deck.card_ids() == original
    assert len(deck.cards()) == 30
    with pytest.raises(IndexError):
        deck.card(15)

    assert deck.delete_card("CS2_029", 1)
    assert deck.num_of_cards() == 29
    assert deck.num_card_in_deck("CS2_029") == 1
    assert deck.num_card_in_deck("CS2_032") == 2
    assert deck.add_card("CS2_231", 2)
    assert deck.num_of_cards() == 31
    with pytest.raises(ValueError, match="exactly 30"):
        deck.validate_construction()
    assert len(deck.cards()) == 31
    assert deck.delete_card("CS2_231", 1)
    assert deck.num_of_cards() == 30
    assert deck.validate_construction() is None

    assert deck.delete_card("CS2_029", 2 * sys.maxsize + 1)
    assert deck.num_of_cards() == 29
    assert deck.num_card_in_deck("CS2_029") == 0
    assert deck.num_card_in_deck("CS2_032") == 2
    assert len(deck.card_ids()) == 29
    assert len(deck.cards()) == 29
    assert deck.cards()[-1].id == "CS2_231"


@pytest.mark.parametrize("format_type,deck_class,error", [
    (pyRosetta.FormatType.UNKNOWN, pyRosetta.CardClass.MAGE, "format"),
    (pyRosetta.FormatType.STANDARD, pyRosetta.CardClass.MAGE, "format mismatch"),
    (pyRosetta.FormatType.CLASSIC, pyRosetta.CardClass.MAGE, "format mismatch"),
    (pyRosetta.FormatType.WILD, pyRosetta.CardClass.INVALID, "class"),
    (pyRosetta.FormatType.WILD, pyRosetta.CardClass.NEUTRAL, "class"),
    (pyRosetta.FormatType.WILD, pyRosetta.CardClass.WHIZBANG, "class"),
    (pyRosetta.FormatType.CLASSIC, pyRosetta.CardClass.DEMONHUNTER, "class"),
])
def test_invalid_deck_class_or_format(format_type, deck_class, error):
    deck = pyRosetta.Deck(format_type, deck_class)
    assert deck.add_card("CS2_168", 1)
    with pytest.raises(ValueError, match=error):
        deck.validate_construction()


def test_wild_core_cards_and_copy_limits():
    manifest = pyRosetta.supported_deck_manifest("fixed_deck_mirror_v1")
    deck = manifest.deck
    assert deck.delete_card("CS2_168", 1)
    assert deck.add_card("CS3_035", 1)
    assert deck.validate_construction() is None
    with pytest.raises(ValueError, match="Unsupported RL deck card: CS3_035"):
        manifest.validate()

    assert not deck.add_card("CORE_CS2_029", 1)
    assert deck.delete_card("CS2_029", 1)
    assert deck.add_card("CORE_CS2_029", 1)
    assert deck.num_card_in_deck("CS2_029") == 1
    assert deck.num_card_in_deck("CORE_CS2_029") == 1
    assert not deck.add_card("CS2_029", 1)
    assert not deck.add_card("CORE_CS2_029", 1)
    assert deck.delete_card("CS3_035", 1)
    assert deck.add_card("DAL_609", 1)
    assert not deck.add_card("CORE_DAL_609", 1)
    assert deck.num_of_cards() == len(deck.cards()) == len(deck.card_ids()) == 30
    assert deck.validate_construction() is None


def test_non_collectible_card():
    deck = pyRosetta.Deck(pyRosetta.FormatType.WILD, pyRosetta.CardClass.MAGE)
    assert deck.add_card("GAME_005", 1)
    with pytest.raises(ValueError, match="Non-collectible deck card: GAME_005"):
        deck.validate_construction()


def test_deck_size_tags():
    tag = pyRosetta.GameTag.DECK_RULE_MOD_DECK_SIZE
    tagged = pyRosetta.Cards.find_card_by_game_tag([tag])
    assert {c.id: c.game_tags[tag] for c in tagged} == {
        "BOT_914": 1, "DAL_800": 1, "REV_018": 40,
    }

    deck = pyRosetta.Deck(pyRosetta.FormatType.WILD, pyRosetta.CardClass.MAGE)
    assert deck.add_card("BOT_914", 1)
    assert deck.validate_construction() is None
    assert deck.add_card("DAL_800", 1)
    assert deck.required_size() == 1
    with pytest.raises(ValueError, match="exactly 1 card"):
        deck.validate_construction()
    assert deck.add_card("REV_018", 1)
    assert [c.id for c in deck.cards()] == deck.card_ids()
    for operation in [deck.required_size, deck.validate_construction]:
        with pytest.raises(ValueError, match="Conflicting deck size"):
            operation()
    assert deck.delete_card("REV_018", 1)
    assert deck.required_size() == 1


def test_required_size_uses_card_metadata(monkeypatch):
    tag = pyRosetta.GameTag.DECK_RULE_MOD_DECK_SIZE
    card = pyRosetta.Cards.find_card_by_id("CS2_231")
    deck = pyRosetta.Deck(pyRosetta.FormatType.WILD, pyRosetta.CardClass.MAGE)
    assert deck.add_card(card.id, 1)
    assert deck.required_size() == 30
    assert tag not in card.game_tags
    # Model a new modifier without changing the pinned card data.
    monkeypatch.setattr(card, "game_tags", {**card.game_tags, tag: 20})
    assert deck.required_size() == 20
    with pytest.raises(ValueError, match="exactly 20"):
        deck.validate_construction()
    source = pyRosetta.supported_deck_manifest("fixed_deck_mirror_v1").deck
    for card_id in source.card_ids()[:19]:
        assert deck.add_card(card_id, 1)
    assert len(deck.cards()) == 20
    assert deck.validate_construction() is None
    monkeypatch.setattr(card, "game_tags", {**card.game_tags, tag: -1})
    with pytest.raises(ValueError, match="Invalid deck size modifier"):
        deck.required_size()


def test_required_size_follows_prince_renathal():
    deck = pyRosetta.supported_deck_manifest("fixed_deck_mirror_v1").deck
    assert deck.required_size() == 30
    assert deck.delete_card("CS2_168", 1)
    assert deck.add_card("REV_018", 1)
    assert deck.required_size() == 40
    assert not deck.add_card("REV_018", 1)
    with pytest.raises(ValueError, match="exactly 40"):
        deck.validate_construction()
    assert len(deck.cards()) == 30

    for card_id in ["CS2_231", "CS2_121", "CS2_122", "CS2_124"]:
        assert deck.add_card(card_id, 2)
    assert deck.add_card("CS2_127", 1)
    assert deck.num_of_cards() == 39
    with pytest.raises(ValueError, match="exactly 40"):
        deck.validate_construction()
    assert not deck.add_card("CS2_023", 2)
    assert deck.add_card("CS2_168", 1)
    assert deck.validate_construction() is None
    original = deck.card_ids()
    assert len(original) == 40
    assert [card.id for card in deck.cards()] == original
    assert not deck.add_card("CS2_127", 1)
    assert deck.card_ids() == original

    assert deck.delete_card("REV_018", 1)
    assert deck.required_size() == 30
    assert deck.num_of_cards() == 39
    assert deck.add_card("CS2_127", 1)
    with pytest.raises(ValueError, match="exactly 30"):
        deck.validate_construction()
    assert deck.delete_card("CS2_127", 1)
    assert deck.add_card("REV_018", 1)
    assert deck.validate_construction() is None


def test_cards_preserve_order_and_borrow_card_objects():
    deck = pyRosetta.Deck(pyRosetta.FormatType.WILD, pyRosetta.CardClass.MAGE)
    for card_id in ["CS2_029", "CS2_032", "CS2_029"]:
        assert deck.add_card(card_id, 1)
    cards = deck.cards()
    assert [card.id for card in cards] == ["CS2_029", "CS2_029", "CS2_032"]
    assert cards[0] is cards[1] is pyRosetta.Cards.find_card_by_id("CS2_029")
    assert deck.delete_card("CS2_029", 2)
    assert deck.cards() == [cards[2]]
    assert cards[0].id == "CS2_029"


def test_num_card_in_deck():
    mage_cards = pyRosetta.Cards.find_card_by_class(pyRosetta.CardClass.MAGE)

    deck = pyRosetta.Deck(pyRosetta.FormatType.WILD, pyRosetta.CardClass.MAGE)
    deck.add_card(mage_cards[0].id, 1)

    deck_cards = deck.cards()
    assert deck_cards[0].id == mage_cards[0].id


def test_card_ids():
    INKEEPER_EXPERT_WARLOCK = "AAEBAfqUAwAPMJMB3ALVA9AE9wTOBtwGkgeeB/sHsQjCCMQI9ggA"
    deck = pyRosetta.DeckCode.decode(INKEEPER_EXPERT_WARLOCK).card_ids()

    assert len(deck) == 30

    for card_id in deck:
        card = pyRosetta.Cards.find_card_by_id(card_id)

        assert (
            card.card_class() == pyRosetta.CardClass.WARLOCK
            or card.card_class() == pyRosetta.CardClass.NEUTRAL
        ) is True

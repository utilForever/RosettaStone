"""Named Decks share the base C++ editor, validation and fingerprint contract."""

import gc
import json

import pyRosetta
import pytest


def mage():
    return pyRosetta.supported_deck_manifest("fixed_deck_mirror_v1")


def test_curated_decks_and_fingerprint_parity():
    manifests = pyRosetta.supported_deck_manifests()
    assert [manifest.id for manifest in manifests] == [
        "fixed_deck_mirror_v1", "wild_warrior_minions_v1"]
    assert [manifest.fingerprint() for manifest in manifests] == [
        "fnv1a64:062677ca83ef7642", "fnv1a64:c54e787a7c3eea3a"]
    for manifest in manifests:
        assert manifest.validate() is None
        assert not hasattr(manifest, "version")
        assert not hasattr(pyRosetta.DeckManifest, "VERSION")
        deck = manifest.deck
        assert isinstance(deck, pyRosetta.Deck)
        assert deck.format_type() == pyRosetta.FormatType.WILD
        assert deck.num_of_cards() == 30
        assert deck.unique_num_of_cards() == 15
        assert [card.id for card in deck.cards()] == deck.card_ids()

        canonical = json.dumps([
            manifest.id, int(deck.format_type()), int(deck.deck_class()),
            sorted(deck.card(i) for i in range(deck.unique_num_of_cards()))
        ], separators=(",", ":")).encode("ascii")
        fingerprint = 14695981039346656037
        for byte in canonical:
            fingerprint = ((fingerprint ^ byte) * 1099511628211) % (2**64)
        assert manifest.fingerprint() == f"fnv1a64:{fingerprint:016x}"

    with pytest.raises(ValueError, match="Unknown supported deck ID"):
        pyRosetta.supported_deck_manifest("missing")
    with pytest.raises(ValueError, match="Deck ID"):
        pyRosetta.DeckManifest().validate()


def test_original_fixture_order_and_fingerprint_identity():
    original_ids = (
        "CS2_168 CS2_171 CS2_172 CS2_120 CS2_173 CS2_125 CS2_118 CS2_182 "
        "CS2_179 CS2_119 CS2_200 CS2_201 CS2_131 CS2_029 CS2_032"
    ).split()
    manifest = mage()
    assert manifest.deck.card_ids() == [key for key in original_ids for _ in range(2)]
    original = manifest.fingerprint()
    manifest.deck = pyRosetta.Deck(pyRosetta.FormatType.WILD, pyRosetta.CardClass.MAGE)
    for card_id in reversed(original_ids):
        assert manifest.deck.add_card(card_id, 1)
        assert manifest.deck.add_card(card_id, 1)
    assert manifest.deck.unique_num_of_cards() == 15
    assert manifest.fingerprint() == original
    assert manifest.deck.card_ids() != mage().deck.card_ids()
    manifest.id = "renamed"
    assert manifest.fingerprint() != original


def test_edits_revalidate_the_owned_deck_and_leave_registry_unchanged():
    manifest = mage()
    deck = manifest.deck
    original = manifest.fingerprint()
    assert not deck.add_card("CS2_168", 1)
    assert manifest.fingerprint() == original
    assert deck.delete_card("CS2_168", 1)
    assert manifest.deck.num_of_cards() == 29
    for operation in [manifest.validate, manifest.fingerprint]:
        with pytest.raises(ValueError, match="exactly 30"):
            operation()
    assert deck.add_card("CS2_231", 1)
    assert manifest.validate() is None
    assert manifest.fingerprint() != original
    assert mage().fingerprint() == original

    pool = pyRosetta.supported_deck_manifests()
    assert pool[0].deck.delete_card("CS2_168", 2)
    assert mage().deck.num_card_in_deck("CS2_168") == 2
    held_deck = mage().deck
    gc.collect()
    assert held_deck.num_of_cards() == 30
    assert [card.id for card in held_deck.cards()] == mage().deck.card_ids()


@pytest.mark.parametrize("deck_id", ["", "invalid deck"])
def test_invalid_identity(deck_id):
    manifest = mage()
    manifest.id = deck_id
    for operation in [manifest.validate, manifest.fingerprint]:
        with pytest.raises(ValueError, match="Deck ID"):
            operation()

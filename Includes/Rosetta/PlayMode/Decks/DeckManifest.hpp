// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_PLAYMODE_DECK_MANIFEST_HPP
#define ROSETTASTONE_PLAYMODE_DECK_MANIFEST_HPP

#include <Rosetta/PlayMode/Decks/Deck.hpp>

#include <string_view>

namespace RosettaStone::PlayMode
{
//! Checks card metadata and mechanics for observation and fixed-deck search.
void ValidateFixedDeckCard(Card& card);

//! A named Deck from the reviewed RL card pool.
struct DeckManifest
{
    std::string id;
    Deck deck;

    //! Checks the ID and Deck::ValidateConstruction(), then requires a
    //! 30-card deck with a reviewed RL class, format and card pool. Checks
    //! current card metadata and mechanics against observation v1 and
    //! fixed-deck search rules.
    //! Throws std::invalid_argument on failure. Revalidate after editing.
    void Validate() const;

    //! Validates and returns a portable, order-independent FNV-1a-64 identity.
    //! Includes all fields; not a security hash or a card-data fingerprint.
    std::string Fingerprint() const;
};

//! Built-in curated decks, including the unchanged fixed_deck_mirror_v1.
//! Initializes card data on first use.
const std::vector<DeckManifest>& GetSupportedDeckManifests();

//! Throws invalid_argument for an unknown built-in deck ID.
const DeckManifest& GetSupportedDeckManifest(std::string_view id);
}  // namespace RosettaStone::PlayMode

#endif  // ROSETTASTONE_PLAYMODE_DECK_MANIFEST_HPP

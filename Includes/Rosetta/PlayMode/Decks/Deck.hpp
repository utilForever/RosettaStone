// Copyright (c) 2019 Chris Ohk, Youngjoong Kim, SeungHyun Jeon

// We are making my contributions/submissions to this project solely in our
// personal capacity and are not conveying any rights to any intellectual
// property of any third parties.

#ifndef ROSETTASTONE_PLAYMODE_DECK_HPP
#define ROSETTASTONE_PLAYMODE_DECK_HPP

#include <Rosetta/Common/Constants.hpp>
#include <Rosetta/Common/Enums/CardEnums.hpp>
#include <Rosetta/PlayMode/Cards/Card.hpp>

#include <string>
#include <utility>
#include <vector>

namespace RosettaStone::PlayMode
{
//!
//! \brief Deck class.
//!
//! Editable constructed deck. Call ValidateConstruction() after editing.
//!
class Deck
{
 public:
    //! Default constructor.
    Deck() = default;

    //! Constructs deck with given \p formatType and \p deckClass.
    //! \param formatType The format type of deck.
    //! \param deckClass The card class of deck.
    Deck(FormatType formatType, CardClass deckClass);

    //! Returns the format type of deck.
    //! \return The format type of deck.
    FormatType GetFormatType() const;

    //! Returns the card class of deck.
    //! \return The card class of deck.
    CardClass GetClass() const;

    //! Returns the sum of the current copy counts, including draft decks.
    std::size_t GetNumOfCards() const;

    //! Returns the required size set by DECK_RULE_MOD_DECK_SIZE, or 30.
    //! Invalid or conflicting values throw std::invalid_argument.
    std::size_t GetRequiredSize() const;

    //! Checks class, format, card eligibility, copy limits and exact size.
    //! Wild accepts Core cards. Reprints share the original's copy limit.
    //! Throws std::invalid_argument on failure. Independent of RL support.
    void ValidateConstruction() const;

    //! Returns the unique number of cards in deck.
    //! \return The unique number of cards in deck.
    std::size_t GetUniqueNumOfCards() const;

    //! Counts copies of the exact \p cardID, keeping printings separate.
    //! \param cardID The ID of the card.
    //! \return The number of cards in deck that matches \p cardID.
    std::size_t GetNumCardInDeck(std::string cardID) const;

    //! Returns card ID and the number of card at \p idx in deck.
    //! \param idx Index of cards in deck.
    //! \return card ID and the number of card at \p idx in deck.
    std::pair<std::string, std::size_t> GetCard(std::size_t idx) const;

    //! Returns one borrowed card pointer per copy, in GetCardIDs() order.
    //! Incomplete lists are returned as edited, without padding or validation.
    std::vector<Card*> GetCards() const;

    //! Add card(s) to deck with given \p cardID and \p numCardToAdd.
    //! Rejects unknown IDs, zero counts, class/copy-limit violations and
    //! additions beyond 40 cards without changing the deck.
    //! \param cardID The ID of the card to add to deck.
    //! \param numCardToAdd The number of card to add to deck.
    //! \return true if card(s) is added to deck successfully, and false
    //! otherwise.
    bool AddCard(std::string cardID, std::size_t numCardToAdd);

    //! Delete card(s) from deck with given \p cardID and \p numCardToDelete.
    //! Deletes up to the available count. Zero or missing cards return false.
    //! \param cardID The ID of the card to delete from deck.
    //! \param numCardToDelete The number of card to delete from deck.
    //! \return true if card(s) is deleted from deck successfully, and false
    //! otherwise.
    bool DeleteCard(std::string cardID, std::size_t numCardToDelete);

    //! Returns a list of card IDs.
    //! \return A list of card IDs.
    std::vector<std::string> GetCardIDs() const;

 private:
    bool CanInclude(const Card& card, std::size_t count) const;

    FormatType m_formatType = FormatType::UNKNOWN;
    CardClass m_class = CardClass::INVALID;

    std::vector<std::pair<std::string, std::size_t>> m_cards;
};
}  // namespace RosettaStone::PlayMode

#endif  // ROSETTASTONE_PLAYMODE_DECK_HPP

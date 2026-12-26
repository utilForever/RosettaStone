// Copyright (c) 2017-2024 Chris Ohk

// We are making my contributions/submissions to this project solely in our
// personal capacity and are not conveying any rights to any intellectual
// property of any third parties.

#include <Rosetta/PlayMode/Cards/Cards.hpp>
#include <Rosetta/PlayMode/Decks/Deck.hpp>

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <utility>

namespace RosettaStone::PlayMode
{
bool Deck::CanInclude(const Card& card, std::size_t count) const
{
    if (m_formatType == FormatType::WILD)
    {
        // Core reprints share the original's copy limit in Wild.
        const auto& id = card.id;
        count += GetNumCardInDeck(id.starts_with("CORE_") ? id.substr(5)
                                                          : "CORE_" + id);
    }

    return count > 0 && count <= card.GetMaxAllowedInDeck() &&
           (card.IsCardClass(m_class) || card.IsCardClass(CardClass::NEUTRAL));
}

Deck::Deck(const FormatType formatType, const CardClass deckClass)
    : m_formatType(formatType), m_class(deckClass)
{
    // Do nothing
}

FormatType Deck::GetFormatType() const
{
    return m_formatType;
}

CardClass Deck::GetClass() const
{
    return m_class;
}

std::size_t Deck::GetNumOfCards() const
{
    std::size_t total = 0;

    for (const auto& entry : m_cards)
    {
        total += entry.second;
    }

    return total;
}

std::size_t Deck::GetRequiredSize() const
{
    std::optional<int> required;

    for (const auto& [id, count] : m_cards)
    {
        const auto& tags = Cards::FindCardByID(id)->gameTags;
        const auto it = tags.find(GameTag::DECK_RULE_MOD_DECK_SIZE);

        if (it == tags.end())
        {
            continue;
        }

        if (it->second <= 0)
        {
            throw std::invalid_argument("Invalid deck size modifier: " + id);
        }

        if (required && *required != it->second)
        {
            throw std::invalid_argument("Conflicting deck size modifiers: " +
                                        id);
        }

        required = it->second;
    }

    return required.value_or(START_DECK_SIZE);
}

void Deck::ValidateConstruction() const
{
    if (m_formatType != FormatType::WILD &&
        m_formatType != FormatType::STANDARD &&
        m_formatType != FormatType::CLASSIC)
    {
        throw std::invalid_argument("Invalid deck format");
    }

    const auto required = GetRequiredSize();
    // One-card deck codes use a placeholder hero with no playable hero power.
    const bool preset = m_class == CardClass::WHIZBANG && required == 1;

    if ((!preset && Cards::GetInstance().GetHeroCard(m_class)->id.empty()) ||
        (m_formatType == FormatType::CLASSIC &&
         m_class == CardClass::DEMONHUNTER))
    {
        throw std::invalid_argument("Invalid deck class for format");
    }

    for (const auto& [id, count] : m_cards)
    {
        const auto* card = Cards::FindCardByID(id);

        if (card->id.empty())
        {
            throw std::invalid_argument("Unknown deck card ID: " + id);
        }

        if (!CanInclude(*card, count))
        {
            throw std::invalid_argument("Invalid deck card count or class: " +
                                        id);
        }

        if (!card->IsCollectible())
        {
            throw std::invalid_argument("Non-collectible deck card: " + id);
        }

        // Core is legal in Wild decks independently of the random card pool.
        if ((m_formatType == FormatType::WILD && !card->IsWildSet() &&
             card->GetCardSet() != CardSet::CORE) ||
            (m_formatType == FormatType::STANDARD && !card->IsStandardSet()) ||
            (m_formatType == FormatType::CLASSIC && !card->IsClassicSet()))
        {
            throw std::invalid_argument("Deck card format mismatch: " + id);
        }
    }

    if (GetNumOfCards() != required)
    {
        throw std::invalid_argument("Deck requires exactly " +
                                    std::to_string(required) +
                                    (required == 1 ? " card" : " cards"));
    }
}

std::size_t Deck::GetUniqueNumOfCards() const
{
    return m_cards.size();
}

std::size_t Deck::GetNumCardInDeck(std::string cardID) const
{
    const auto cardIter = std::find_if(
        m_cards.begin(), m_cards.end(),
        [&cardID](const std::pair<std::string, std::size_t>& elem) {
            return elem.first == cardID;
        });

    // A card is in deck
    if (cardIter != m_cards.end())
    {
        return (*cardIter).second;
    }

    return 0;
}

std::pair<std::string, std::size_t> Deck::GetCard(std::size_t idx) const
{
    return m_cards.at(idx);
}

std::vector<Card*> Deck::GetCards() const
{
    std::vector<Card*> cards;
    cards.reserve(GetNumOfCards());

    for (const auto& [id, num] : m_cards)
    {
        cards.insert(cards.end(), num, Cards::FindCardByID(id));
    }

    return cards;
}

bool Deck::AddCard(std::string cardID, std::size_t numCardToAdd)
{
    if (numCardToAdd == 0 ||
        numCardToAdd > MAX_EDITABLE_DECK_SIZE - GetNumOfCards())
    {
        return false;
    }

    const auto* card = Cards::GetInstance().FindCardByID(cardID);
    const auto entry = std::ranges::find_if(
        m_cards, [&cardID](const auto& item) { return item.first == cardID; });
    const auto count =
        numCardToAdd + (entry == m_cards.end() ? 0 : entry->second);

    if (card->id.empty() || !CanInclude(*card, count))
    {
        return false;
    }

    if (entry == m_cards.end())
    {
        m_cards.emplace_back(std::move(cardID), count);
    }
    else
    {
        entry->second = count;
    }

    return true;
}

bool Deck::DeleteCard(std::string cardID, std::size_t numCardToDelete)
{
    if (numCardToDelete == 0)
    {
        return false;
    }

    const auto cardIter = std::find_if(
        m_cards.begin(), m_cards.end(),
        [&cardID](const std::pair<std::string, std::size_t>& elem) {
            return elem.first == cardID;
        });

    // A card is in deck
    if (cardIter != m_cards.end())
    {
        // Remove a given number of cards from deck
        cardIter->second -= std::min(cardIter->second, numCardToDelete);

        // Remove the entry only when its last copy has been deleted.
        if (cardIter->second == 0)
        {
            m_cards.erase(cardIter);
        }

        return true;
    }

    return false;
}

std::vector<std::string> Deck::GetCardIDs() const
{
    std::vector<std::string> ret;
    ret.reserve(GetNumOfCards());

    for (const auto& card : m_cards)
    {
        for (std::size_t i = 0; i < card.second; ++i)
        {
            ret.emplace_back(card.first);
        }
    }

    return ret;
}
}  // namespace RosettaStone::PlayMode

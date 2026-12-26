// Copyright (c) 2026 Chris Ohk

#include <Rosetta/PlayMode/Decks/DeckManifest.hpp>
#include <Rosetta/PlayMode/Cards/Cards.hpp>
#include <Rosetta/PlayMode/Triggers/MultiTrigger.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <stdexcept>

namespace RosettaStone::PlayMode
{
void ValidateFixedDeckCard(Card& card)
{
    if (card.id.empty() || card.dbfID <= 0 ||
        Cards::FindCardByDbfID(card.dbfID) != &card)
    {
        throw std::invalid_argument("Fixed decks require known card metadata");
    }

    const auto type = card.GetCardType();
    const auto* trigger = card.power.GetTrigger();
    const auto tagValue = [&card](GameTag tag) {
        const auto it = card.gameTags.find(tag);
        return it == card.gameTags.end() ? 0 : it->second;
    };

    if (!card.IsCollectible() ||
        (type != CardType::MINION && type != CardType::SPELL &&
         type != CardType::WEAPON) ||
        card.IsUntouchable() || tagValue(GameTag::REBORN) != 0 ||
        tagValue(GameTag::DORMANT) == 1 ||
        (type == CardType::MINION &&
         tagValue(GameTag::SPELLPOWER_NATURE) != 0) ||
        card.IsSecret() || card.IsQuest() ||
        card.HasGameTag(GameTag::SIDEQUEST) ||
        card.HasGameTag(GameTag::QUESTLINE) || !card.chooseCardIDs.empty() ||
        !card.power.GetTopdeckTask().empty() ||
        (trigger && (dynamic_cast<const MultiTrigger*>(trigger) ||
                     trigger->triggerActivation != TriggerActivation::PLAY)))
    {
        throw std::invalid_argument("Unsupported fixed-deck card");
    }
}

const std::vector<DeckManifest>& GetSupportedDeckManifests()
{
    // Reviewed for observation/policy v1 and ordinary-draw determinization.
    // Keep the original order: seeded shuffles depend on the input order.
    static const std::vector<DeckManifest> manifests = [] {
        std::vector<DeckManifest> result{
            { "fixed_deck_mirror_v1", Deck(FormatType::WILD, CardClass::MAGE) },
            { "wild_warrior_minions_v1",
              Deck(FormatType::WILD, CardClass::WARRIOR) }
        };

        for (auto& manifest : result)
        {
            auto ids = std::array{ "CS2_168", "CS2_171", "CS2_172", "CS2_120",
                                   "CS2_173", "CS2_125", "CS2_118", "CS2_182",
                                   "CS2_179", "CS2_119", "CS2_200", "CS2_201",
                                   "CS2_131", "CS2_029", "CS2_032" };

            if (manifest.deck.GetClass() == CardClass::WARRIOR)
            {
                ids[13] = "CS2_231";  // Wisp
                ids[14] = "CS2_121";  // Frostwolf Grunt (Taunt)
            }

            for (const auto* id : ids)
            {
                if (!manifest.deck.AddCard(id, 2))
                {
                    throw std::logic_error("Invalid supported deck card: " +
                                           std::string(id));
                }
            }
        }

        return result;
    }();

    return manifests;
}

const DeckManifest& GetSupportedDeckManifest(std::string_view id)
{
    for (const auto& manifest : GetSupportedDeckManifests())
    {
        if (manifest.id == id)
        {
            return manifest;
        }
    }

    throw std::invalid_argument("Unknown supported deck ID: " +
                                std::string(id));
}

void DeckManifest::Validate() const
{
    if (id.empty() || !std::ranges::all_of(id, [](char ch) {
            return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                   ch == '_' || ch == '-';
        }))
    {
        throw std::invalid_argument(
            "Deck ID must use lowercase a-z, 0-9, _ or -");
    }

    deck.ValidateConstruction();

    if (deck.GetNumOfCards() != START_DECK_SIZE)
    {
        throw std::invalid_argument("Unsupported RL deck size: " +
                                    std::to_string(deck.GetNumOfCards()));
    }

    const auto& pool = GetSupportedDeckManifests();
    const bool supported = std::ranges::any_of(pool, [&](const auto& manifest) {
        return manifest.deck.GetFormatType() == deck.GetFormatType() &&
               manifest.deck.GetClass() == deck.GetClass();
    });

    if (!supported)
    {
        throw std::invalid_argument(
            "Unsupported RL deck class/format combination");
    }

    // Each card must also be reviewed for observation, actions and search.
    for (std::size_t i = 0; i < deck.GetUniqueNumOfCards(); ++i)
    {
        const auto cardID = deck.GetCard(i).first;

        if (std::ranges::none_of(pool, [&](const auto& manifest) {
                return manifest.deck.GetNumCardInDeck(cardID) != 0;
            }))
        {
            throw std::invalid_argument("Unsupported RL deck card: " + cardID);
        }

        ValidateFixedDeckCard(*Cards::FindCardByID(cardID));
    }
}

std::string DeckManifest::Fingerprint() const
{
    Validate();

    std::vector<std::pair<std::string, std::size_t>> sortedCards;

    for (std::size_t i = 0; i < deck.GetUniqueNumOfCards(); ++i)
    {
        sortedCards.push_back(deck.GetCard(i));
    }

    std::ranges::sort(sortedCards);

    const auto canonical =
        nlohmann::json{ id, static_cast<int>(deck.GetFormatType()),
                        static_cast<int>(deck.GetClass()), sortedCards }
            .dump();
    std::uint64_t hash = 14695981039346656037ULL;

    for (const unsigned char byte : canonical)
    {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }

    char digits[16];
    const auto [end, error] =
        std::to_chars(digits, digits + sizeof(digits), hash, 16);

    return "fnv1a64:" + std::string(sizeof(digits) - (end - digits), '0') +
           std::string(digits, end);
}
}  // namespace RosettaStone::PlayMode

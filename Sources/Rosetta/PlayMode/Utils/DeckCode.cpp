// Copyright (c) 2017-2024 Chris Ohk

// We are making my contributions/submissions to this project solely in our
// personal capacity and are not conveying any rights to any intellectual
// property of any third parties.

#include <Rosetta/Common/Constants.hpp>
#include <Rosetta/Common/Utils.hpp>
#include <Rosetta/PlayMode/Cards/Cards.hpp>
#include <Rosetta/PlayMode/Utils/DeckCode.hpp>

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace RosettaStone::PlayMode
{
Deck DeckCode::Decode(std::string_view deckCode)
{
    const std::vector<unsigned char> code = DecodeBase64(deckCode);
    std::size_t pos = 0;

    if (code.empty())
    {
        throw std::runtime_error("Invalid deck code");
    }

    const auto ReadVarint = [&code, &pos] {
        int result = 0;

        for (int shift = 0; shift < std::numeric_limits<int>::digits;
             shift += 7)
        {
            if (pos >= code.size())
            {
                throw std::runtime_error("Unexpected EOF while reading varint");
            }

            const int ch = code[pos++];
            const int payload = ch & 0x7f;

            if (payload > (std::numeric_limits<int>::max() >> shift))
            {
                break;
            }

            result |= payload << shift;

            if ((ch & 0x80) == 0)
            {
                return result;
            }
        }

        throw std::runtime_error("Deck code varint out of range");
    };

    if (code[pos] != '\0')
    {
        throw std::runtime_error("Invalid deck code");
    }

    ++pos;

    if (ReadVarint() != DECK_CODE_VERSION)
    {
        throw std::runtime_error("Version mismatch");
    }

    const auto format = static_cast<FormatType>(ReadVarint());

    if (format != FormatType::STANDARD && format != FormatType::WILD)
    {
        throw std::runtime_error("Invalid format type");
    }

    if (ReadVarint() != 1)
    {
        throw std::runtime_error("Hero count must be 1");
    }

    const Card* hero = Cards::GetInstance().FindCardByDbfID(ReadVarint());

    if (!hero || hero->id.empty() || hero->GetCardType() != CardType::HERO ||
        hero->GetCardClass() == CardClass::INVALID)
    {
        throw std::runtime_error("Invalid hero");
    }

    const bool portrait =
        hero->GetCardSet() == CardSet::HERO_SKINS && hero->IsCollectible();
    const bool preset = hero->GetCardClass() == CardClass::WHIZBANG &&
                        (hero->id == "BOT_914h" || hero->id == "DAL_800h");

    if (!portrait && !preset)
    {
        throw std::runtime_error("Invalid hero");
    }

    Deck deckInfo(format, hero->GetCardClass());

    // The third group stores an explicit copy count after each card ID.
    for (const int copies : { 1, 2, 0 })
    {
        const std::size_t entries = ReadVarint();
        const auto remaining =
            MAX_EDITABLE_DECK_SIZE - deckInfo.GetNumOfCards();

        if (entries > remaining / std::max(copies, 1))
        {
            throw std::runtime_error("Invalid deck card group size");
        }

        for (std::size_t i = 0; i < entries; ++i)
        {
            const int cardID = ReadVarint();
            const int count = copies == 0 ? ReadVarint() : copies;
            const auto* card = Cards::FindCardByDbfID(cardID);

            if (!card || card->id.empty())
            {
                throw std::runtime_error("Invalid card");
            }

            if (!deckInfo.AddCard(card->id, count))
            {
                throw std::runtime_error("Invalid deck card count or class");
            }
        }
    }

    // The last entry may change the required size. Allow incomplete imports.
    try
    {
        if (deckInfo.GetNumOfCards() > deckInfo.GetRequiredSize())
        {
            throw std::runtime_error("Invalid deck card count or class");
        }
    }
    catch (const std::invalid_argument& error)
    {
        throw std::runtime_error(error.what());
    }

    return deckInfo;
}
}  // namespace RosettaStone::PlayMode

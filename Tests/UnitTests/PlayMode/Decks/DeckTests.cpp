// Copyright (c) 2017-2024 Chris Ohk

// We are making my contributions/submissions to this project solely in our
// personal capacity and are not conveying any rights to any intellectual
// property of any third parties.

#include "doctest_proxy.hpp"

#include <Rosetta/Common/Enums/CardEnums.hpp>
#include <Rosetta/PlayMode/Cards/Cards.hpp>
#include <Rosetta/PlayMode/Decks/Deck.hpp>
#include <Rosetta/PlayMode/Games/GameConfig.hpp>
#include <Rosetta/PlayMode/Utils/DeckCode.hpp>

#include <limits>

using namespace RosettaStone;
using namespace PlayMode;

TEST_CASE("[Deck] - Constructors")
{
    const Deck deck1;
    CHECK_EQ(deck1.GetClass(), CardClass::INVALID);
    CHECK_EQ(deck1.GetNumOfCards(), 0u);
    CHECK(deck1.GetCards().empty());
    CHECK_EQ(deck1.GetRequiredSize(), 30u);

    const Deck deck2(FormatType::STANDARD, CardClass::MAGE);
    CHECK_EQ(deck2.GetFormatType(), FormatType::STANDARD);
    CHECK_EQ(deck2.GetClass(), CardClass::MAGE);
    CHECK_EQ(deck2.GetNumOfCards(), 0u);
}

TEST_CASE("[Deck] - CardControl")
{
    std::vector<Card*> druidCards =
        Cards::GetInstance().FindCardByClass(CardClass::DRUID);
    std::vector<Card*> mageCards =
        Cards::GetInstance().FindCardByClass(CardClass::MAGE);

    Deck deck(FormatType::WILD, CardClass::MAGE);
    CHECK(deck.AddCard(mageCards.at(0)->id, 1));
    CHECK_EQ(deck.GetCard(0).second, 1u);
    CHECK(deck.AddCard(mageCards.at(0)->id, 1));
    CHECK_EQ(deck.GetCard(0).second, 2u);
    CHECK_FALSE(deck.AddCard(mageCards.at(0)->id, 1));
    CHECK_FALSE(deck.AddCard(mageCards.at(1)->id, 3));
    CHECK_FALSE(deck.AddCard(druidCards.at(0)->id, 1));

    CHECK_EQ(deck.GetUniqueNumOfCards(), 1u);
    CHECK_EQ(deck.GetNumOfCards(), 2u);

    CHECK_EQ(deck.GetCard(0).second, 2u);
    CHECK(deck.DeleteCard(mageCards.at(0)->id, 1));
    CHECK_EQ(deck.GetCard(0).second, 1u);
    CHECK_EQ(deck.GetNumOfCards(), 1u);
    CHECK(deck.DeleteCard(mageCards.at(0)->id, 4));
    CHECK_EQ(deck.GetNumOfCards(), 0u);
    CHECK_EQ(deck.GetUniqueNumOfCards(), 0u);
    CHECK_FALSE(deck.DeleteCard(mageCards.at(0)->id, 1));
    CHECK_FALSE(deck.DeleteCard(druidCards.at(0)->id, 1));
}

TEST_CASE("[Deck] - SafeEditingBoundaries")
{
    Deck deck(FormatType::WILD, CardClass::MAGE);

    CHECK_FALSE(deck.AddCard("missing_card", 1));
    CHECK_FALSE(deck.AddCard("", 1));
    CHECK_FALSE(deck.AddCard("CS2_029", 0));
    CHECK_FALSE(
        deck.AddCard("CS2_029", std::numeric_limits<std::size_t>::max()));
    CHECK_FALSE(deck.AddCard("EX1_561", 2));  // Legendary Alexstrasza
    CHECK_FALSE(deck.AddCard("CFM_321", 1));  // Grimy Goons only
    CHECK_EQ(deck.GetNumOfCards(), 0u);
    CHECK(deck.GetCardIDs().empty());
    CHECK_THROWS_AS(deck.GetCard(0), std::out_of_range);
}

TEST_CASE("[Deck] - InvalidConstruction")
{
    Deck deck;
    std::string error;

    SUBCASE("Invalid format")
    {
        deck = Deck(FormatType::UNKNOWN, CardClass::MAGE);
        error = "format";
    }
    SUBCASE("Invalid class")
    {
        deck = Deck(FormatType::WILD, CardClass::NEUTRAL);
        error = "class";
    }
    SUBCASE("Preset hero without a one-card deck rule")
    {
        deck = Deck(FormatType::WILD, CardClass::WHIZBANG);
        REQUIRE(deck.AddCard("CS2_168", 1));
        error = "class";
    }
    SUBCASE("Class unavailable in Classic")
    {
        deck = Deck(FormatType::CLASSIC, CardClass::DEMONHUNTER);
        error = "class";
    }
    SUBCASE("Non-collectible card")
    {
        deck = Deck(FormatType::WILD, CardClass::MAGE);
        REQUIRE(deck.AddCard("GAME_005", 2));
        error = "Non-collectible";
    }
    SUBCASE("Wrong Standard format")
    {
        deck = Deck(FormatType::STANDARD, CardClass::MAGE);
        REQUIRE(deck.AddCard("CS2_168", 2));
        error = "format mismatch";
    }
    SUBCASE("Wrong Classic format")
    {
        deck = Deck(FormatType::CLASSIC, CardClass::MAGE);
        REQUIRE(deck.AddCard("REV_018", 1));
        error = "format mismatch: REV_018";
    }
    SUBCASE("Empty deck")
    {
        deck = Deck(FormatType::WILD, CardClass::MAGE);
        error = "exactly 30";
    }

    CHECK_THROWS_WITH_AS(deck.ValidateConstruction(), doctest::Contains(error),
                         std::invalid_argument);
}

TEST_CASE("[Deck] - DeckSizeModifiers")
{
    constexpr auto tag = GameTag::DECK_RULE_MOD_DECK_SIZE;

    CHECK_FALSE(Cards::GetInstance().FindCardByID("CS2_168")->HasGameTag(tag));
    CHECK_EQ(Cards::FindCardByID("REV_018")->gameTags.at(tag), 40);

    for (const auto* id : { "BOT_914", "DAL_800" })
    {
        CAPTURE(id);

        Deck deck(FormatType::WILD, CardClass::MAGE);

        REQUIRE(deck.AddCard(id, 1));
        REQUIRE_EQ(deck.GetCards().size(), 1u);
        CHECK_EQ(deck.GetCards().front()->gameTags.at(tag), 1);
        CHECK_EQ(deck.GetRequiredSize(), 1u);
        CHECK_NOTHROW(deck.ValidateConstruction());
        CHECK_THROWS_WITH_AS(GameConfig::MakeStartingDeck(deck),
                             "Unsupported simulation deck size: 1",
                             std::invalid_argument);

        REQUIRE(deck.AddCard("REV_018", 1));
        CHECK_EQ(deck.GetCards().size(), 2u);
        CHECK_THROWS_WITH_AS(deck.GetRequiredSize(),
                             doctest::Contains("Conflicting deck size"),
                             std::invalid_argument);
        CHECK_THROWS_AS(deck.ValidateConstruction(), std::invalid_argument);
        REQUIRE(deck.DeleteCard(id, 1));
        CHECK_EQ(deck.GetRequiredSize(), 40u);
    }

    Deck deck(FormatType::WILD, CardClass::MAGE);

    REQUIRE(deck.AddCard("BOT_914", 1));
    REQUIRE(deck.AddCard("DAL_800", 1));
    CHECK_EQ(deck.GetRequiredSize(), 1u);
    CHECK_THROWS_WITH_AS(deck.ValidateConstruction(),
                         "Deck requires exactly 1 card", std::invalid_argument);
}

TEST_CASE("[Deck] - GetNumCardInDeck")
{
    std::vector<Card*> mageCards =
        Cards::GetInstance().FindCardByClass(CardClass::MAGE);

    Deck deck(FormatType::WILD, CardClass::MAGE);
    deck.AddCard(mageCards.at(0)->id, 1);

    CHECK_EQ(deck.GetNumCardInDeck(mageCards.at(0)->id), 1u);
    CHECK_EQ(deck.GetNumCardInDeck(mageCards.at(1)->id), 0u);
}

TEST_CASE("[Deck] - GetCards")
{
    Deck deck(FormatType::WILD, CardClass::MAGE);

    REQUIRE(deck.AddCard("CS2_029", 1));
    REQUIRE(deck.AddCard("CS2_032", 1));
    REQUIRE(deck.AddCard("CS2_029", 1));

    const std::vector<Card*> cards = deck.GetCards();

    REQUIRE_EQ(cards.size(), 3u);
    CHECK_EQ(cards[0], Cards::FindCardByID("CS2_029"));
    CHECK_EQ(cards[1], cards[0]);
    CHECK_EQ(cards[2], Cards::FindCardByID("CS2_032"));
}

TEST_CASE("[Deck] - GetCardIDs")
{
    const std::string INNKEEPER_EXPERT_WARLOCK =
        "AAEBAfqUAwAPMJMB3ALVA9AE9wTOBtwGkgeeB/sHsQjCCMQI9ggA";
    auto deck = DeckCode::Decode(INNKEEPER_EXPERT_WARLOCK).GetCardIDs();

    CHECK_EQ(deck.size(), 30u);

    for (const auto& cardID : deck)
    {
        Card* card = Cards::GetInstance().FindCardByID(cardID);
        CHECK_EQ((card->GetCardClass() == CardClass::WARLOCK ||
                  card->GetCardClass() == CardClass::NEUTRAL),
                 true);
    }
}

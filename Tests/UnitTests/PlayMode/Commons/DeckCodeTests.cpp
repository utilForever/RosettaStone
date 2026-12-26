// Copyright (c) 2017-2024 Chris Ohk

// We are making my contributions/submissions to this project solely in our
// personal capacity and are not conveying any rights to any intellectual
// property of any third parties.

#include "doctest_proxy.hpp"

#include <Rosetta/PlayMode/Utils/DeckCode.hpp>

using namespace RosettaStone;
using namespace PlayMode;

TEST_CASE("[DeckString] - RejectsInvalidStartingHeroes")
{
    for (const auto* code :
         { "AAEBAbsCAAAA",        // Fireball
           "AAEBAaOjAwAAAA==",    // Adventure boss DALA_BOSS_03h
           "AAEBAdzxBAAAAA==",    // Non-collectible skin HERO_03r
           "AAEBAZvTAgAAAA==" })  // Frost Lich Jaina
    {
        CHECK_THROWS_WITH_AS(DeckCode::Decode(code), "Invalid hero",
                             std::runtime_error);
    }
}

TEST_CASE("[DeckString] - AcceptsHeroSkinAndFullSingleCopyGroup")
{
    // Medivh (HERO_08a) with 39 distinct Legacy cards and Prince Renathal.
    const auto deck = DeckCode::Decode(
        "AAEBAY0WKClDTVqEAZ0BrwG/AdgBgQKcAqECtAK7AtMChQOLA50DvQO/A/AD/gOL"
        "BI0EkgSrBLQExgTLBOAE7gT7BIgFlgWeBaAFyAXgBeMFl+8EAAA=");
    CHECK_EQ(deck.GetClass(), CardClass::MAGE);
    CHECK_EQ(deck.GetUniqueNumOfCards(), MAX_EDITABLE_DECK_SIZE);
    CHECK_NOTHROW(deck.ValidateConstruction());
}

TEST_CASE("[DeckString] - RejectsInvalidVarints")
{
    // A single-copy group size of 2^31 used to skip directly to 15 pairs.
    for (const auto* code :
         { "AAEBAf0EgICAgAgPvwGIBdgB2QrjBZ4J9Qxa+wTaCpYNlw3uBLsC7AcA",
           "AAEBAf0EgICAgIAA" })  // Six-byte varint
    {
        CHECK_THROWS_WITH_AS(DeckCode::Decode(code),
                             "Deck code varint out of range",
                             std::runtime_error);
    }

    CHECK_THROWS_WITH_AS(DeckCode::Decode("AAEBAf0EgA=="),
                         "Unexpected EOF while reading varint",
                         std::runtime_error);
}

TEST_CASE("[DeckString] - RejectsGroupsLargerThanRemainingSpace")
{
    for (const auto* code :
         { "AAEBAf0E/////wcAAA==",  // 2^31 - 1 fits int, exceeds capacity
           "AAEBAf0EKQ==",          // 41 singles
           "AAEBAf0EAbsCFA==",      // One single, then 20 pairs
           "AAEBAf0EAAG7Aic=" })    // One pair, then 39 explicit counts
    {
        CHECK_THROWS_WITH_AS(DeckCode::Decode(code),
                             "Invalid deck card group size",
                             std::runtime_error);
    }
}

TEST_CASE("[DeckString] - RejectsInvalidAdditions")
{
    for (const auto* code :
         { "AAEBAf0EAAABuwIA",      // Zero Fireballs
           "AAEBAf0EAAABuwID",      // Three Fireballs
           "AAEBAf0EAbsCAbsCAA==",  // Three copies across separate entries
           "AAEBAf0EAZEDAAA=",      // Warrior card in a Mage deck
           "AAEBAf0EAq2KA7MBAAA=",  // Whizbang plus another card
           // 31 cards without a size modifier
           "AAEBAf0EAbMBD78BiAXYAdkK4wWeCfUMWvsE2gqWDZcN7gS7AuwHAA==" })
    {
        CHECK_THROWS_WITH(DeckCode::Decode(code),
                          "Invalid deck card count or class");
    }
}

TEST_CASE("[DeckString] - PresetDecks")
{
    for (const auto* code : { "AAEBAb+RAwGtigMAAA==", "AAEBAYO9AwHvtQMAAA==" })
    {
        const auto deck = DeckCode::Decode(code);
        CHECK_EQ(deck.GetClass(), CardClass::WHIZBANG);
        CHECK_EQ(deck.GetRequiredSize(), 1u);
        CHECK_EQ(deck.GetCards().size(), 1u);
        CHECK_NOTHROW(deck.ValidateConstruction());
    }

    // Prince Renathal and Whizbang require different deck sizes.
    CHECK_THROWS_WITH_AS(DeckCode::Decode("AAEBAf0EApfvBK2KAwAA"),
                         doctest::Contains("Conflicting deck size"),
                         std::runtime_error);
}

TEST_CASE("[DeckString] - DecodesPrinceRenathalInLastGroup")
{
    // The first two groups contain 39 cards. REV_018 is the final entry.
    const auto deck = DeckCode::Decode(
        "AAEBAf0EAUMTKVqzAb8B2AGhArsC7gT7BIgF4wXsB54J2QraCvkK9QyWDZcNAZfvBAE=");
    CHECK_EQ(deck.GetNumOfCards(), 40u);
    CHECK_EQ(deck.GetNumCardInDeck("REV_018"), 1u);
    REQUIRE_EQ(deck.GetCards().size(), 40u);
    CHECK_EQ(deck.GetCards().back()->id, "REV_018");
    CHECK_NOTHROW(deck.ValidateConstruction());
}

TEST_CASE("[DeckString] - Decode")
{
    CHECK_THROWS(DeckCode::Decode(""));
    CHECK_THROWS(DeckCode::Decode("AAECAR8I"));
    CHECK_THROWS(DeckCode::Decode("AAECAb+EPQAAAA=="));
    CHECK_THROWS_WITH(DeckCode::Decode("AAECAR8Bv4Q9AAA="), "Invalid card");
    CHECK_THROWS_WITH(DeckCode::Decode("AAECAR8AAb+EPQA="), "Invalid card");
    CHECK_THROWS_WITH(DeckCode::Decode("AAECAR8AAAG/hD0B"), "Invalid card");
    CHECK_THROWS(
        DeckCode::Decode("AQECAR8IxwOHBMkErgaggAOnggObhQPWmQMLngGoArU"
                         "DxQj+DJjwAu/xAvWJA+aWA/mWA76YAwA="));
    CHECK_THROWS(
        DeckCode::Decode("AAICAR8IxwOHBMkErgaggAOnggObhQPWmQMLngGoArU"
                         "DxQj+DJjwAu/xAvWJA+aWA/mWA76YAwA="));
    CHECK_THROWS(
        DeckCode::Decode("AAESAR8IxwOHBMkErgaggAOnggObhQPWmQMLngGoArU"
                         "DxQj+DJjwAu/xAvWJA+aWA/mWA76YAwA="));
    CHECK_THROWS(
        DeckCode::Decode("AAECAh8FCMcDhwTJBK4GoIADp4IDm4UD1pkDC54BqAK"
                         "1A8UI/gyY8ALv8QL1iQPmlgP5lgO+mAMA"));
    CHECK_THROWS(
        DeckCode::Decode("AAECAQAIxwOHBMkErgaggAOnggObhQPWmQMLngGoArU"
                         "DxQj+DJjwAu/xAvWJA+aWA/mWA76YAwA="));

    Deck info = DeckCode::Decode(
        "AAECAR8IxwOHBMkErgaggAOnggObhQPWmQMLngGoArUDxQj+DJjwAu/xAvWJA+aWA/"
        "mWA76YAwA=");
    CHECK_EQ(info.GetClass(), CardClass::HUNTER);
    CHECK_EQ(info.GetNumOfCards(), 30u);
    CHECK_EQ(info.GetNumCardInDeck("EX1_080"), 2);   // Secretkeeper
    CHECK_EQ(info.GetNumCardInDeck("EX1_610"), 1);   // Explosive Trap
    CHECK_EQ(info.GetNumCardInDeck("EX1_611"), 1);   // Freezing Trap
    CHECK_EQ(info.GetNumCardInDeck("GIL_577"), 2);   // Rat Trap
    CHECK_EQ(info.GetNumCardInDeck("EX1_554"), 1);   // Snake Trap
    CHECK_EQ(info.GetNumCardInDeck("EX1_609"), 1);   // Snipe
    CHECK_EQ(info.GetNumCardInDeck("DAL_086"), 2);   // Sunreaver Spy
    CHECK_EQ(info.GetNumCardInDeck("NEW1_031"), 2);  // Animal Companion
    CHECK_EQ(info.GetNumCardInDeck("EX1_617"), 2);   // Deadly Shot
    CHECK_EQ(info.GetNumCardInDeck("EX1_536"), 2);   // Eaglehorn Bow
    CHECK_EQ(info.GetNumCardInDeck("EX1_539"), 2);   // Kill Command
    CHECK_EQ(info.GetNumCardInDeck("TRL_530"), 2);   // Masked Contender
    CHECK_EQ(info.GetNumCardInDeck("DAL_558"), 1);   // Archmage Vargoth
    CHECK_EQ(info.GetNumCardInDeck("GIL_622"), 2);   // Lifedrinker
    CHECK_EQ(info.GetNumCardInDeck("DAL_371"), 2);   // Marked Shot
    CHECK_EQ(info.GetNumCardInDeck("BOT_573"), 1);   // Subject 9
    CHECK_EQ(info.GetNumCardInDeck("BOT_548"), 1);   // Zilliax
    CHECK_EQ(info.GetNumCardInDeck("DAL_378"), 2);   // Unleash the Beast
    CHECK_EQ(info.GetNumCardInDeck("TRL_065"), 1);   // Zul'jin

    // The same deck encoded with explicit counts for all its pairs.
    const auto info2 = DeckCode::Decode(
        "AAECAR8IxwOHBMkErgaggAOnggObhQPWmQMAC54BAqgCArUDAsUIAv4MApjwAgLv8QIC9Y"
        "kDAuaWAwL5lgMCvpgDAg==");
    CHECK_EQ(info2.GetClass(), info.GetClass());
    CHECK_EQ(info2.GetFormatType(), info.GetFormatType());
    CHECK_EQ(info2.GetCardIDs(), info.GetCardIDs());
}

// Copyright (c) 2026 Chris Ohk

#include "doctest_proxy.hpp"

#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>
#include <Rosetta/PlayMode/Decks/DeckManifest.hpp>
#include <Rosetta/PlayMode/Utils/DeckCode.hpp>

#include <algorithm>
#include <utility>

using namespace RosettaStone;
using namespace PlayMode;

TEST_CASE("[DeckManifest] - IdentityAndOriginalFixture")
{
    const auto& manifests = GetSupportedDeckManifests();

    REQUIRE_EQ(manifests.size(), 2u);
    CHECK_EQ(manifests[0].Fingerprint(), "fnv1a64:062677ca83ef7642");
    CHECK_EQ(manifests[1].Fingerprint(), "fnv1a64:c54e787a7c3eea3a");
    CHECK_THROWS_AS(GetSupportedDeckManifest("missing"), std::invalid_argument);

    constexpr std::array originalIDs{ "CS2_168", "CS2_171", "CS2_172",
                                      "CS2_120", "CS2_173", "CS2_125",
                                      "CS2_118", "CS2_182", "CS2_179",
                                      "CS2_119", "CS2_200", "CS2_201",
                                      "CS2_131", "CS2_029", "CS2_032" };
    const auto& manifest = GetSupportedDeckManifest("fixed_deck_mirror_v1");
    const auto& [id, deck] = manifest;

    CHECK_EQ(id, "fixed_deck_mirror_v1");
    CHECK_NOTHROW(manifest.Validate());

    const auto cards = deck.GetCards();

    for (std::size_t i = 0; i < originalIDs.size(); ++i)
    {
        CHECK_EQ(cards[2 * i]->id, originalIDs[i]);
        CHECK_EQ(cards[2 * i + 1]->id, originalIDs[i]);
    }

    for (const auto starter : { PlayerType::PLAYER1, PlayerType::PLAYER2 })
    {
        const auto config = FixedDeckMirrorConfig(starter);

        CHECK(std::ranges::equal(config.player1Deck, cards));
        CHECK(std::ranges::equal(config.player2Deck, cards));
        CHECK_EQ(config.player1Class, deck.GetClass());
        CHECK_EQ(config.player2Class, deck.GetClass());
        CHECK_EQ(config.formatType, deck.GetFormatType());
        CHECK_EQ(config.startPlayer, starter);
        CHECK(config.skipMulligan);
        CHECK(config.doShuffle);
        CHECK_FALSE(config.doFillDecks);
    }

    auto changed = manifest;
    changed.deck = Deck(deck.GetFormatType(), deck.GetClass());

    for (auto it = originalIDs.rbegin(); it != originalIDs.rend(); ++it)
    {
        REQUIRE(changed.deck.AddCard(*it, 1));
        REQUIRE(changed.deck.AddCard(*it, 1));
    }

    CHECK_EQ(changed.Fingerprint(), manifest.Fingerprint());
    CHECK_NE(changed.deck.GetCardIDs(), deck.GetCardIDs());

    changed.id = "renamed";

    CHECK_NE(changed.Fingerprint(), manifest.Fingerprint());

    changed = manifest;

    REQUIRE(changed.deck.DeleteCard("CS2_168", 1));
    CHECK_THROWS_WITH_AS(changed.Fingerprint(),
                         "Deck requires exactly 30 cards",
                         std::invalid_argument);
    REQUIRE(changed.deck.AddCard("CS2_231", 1));
    CHECK_NOTHROW(changed.Validate());
    CHECK_NE(changed.Fingerprint(), manifest.Fingerprint());
    CHECK_EQ(deck.GetNumCardInDeck("CS2_168"), 2u);
    CHECK_EQ(deck.GetNumCardInDeck("CS2_231"), 0u);

    changed = manifests[1];
    changed.deck = Deck(FormatType::WILD, CardClass::MAGE);

    for (const auto& cardID : manifests[1].deck.GetCardIDs())
    {
        REQUIRE(changed.deck.AddCard(cardID, 1));
    }

    CHECK_NE(changed.Fingerprint(), manifests[1].Fingerprint());
}

TEST_CASE("[DeckManifest] - InvalidIdentityOrConstruction")
{
    auto manifest = GetSupportedDeckManifest("fixed_deck_mirror_v1");
    std::string error;

    SUBCASE("Empty identity")
    {
        manifest.id.clear();
        error = "Deck ID";
    }
    SUBCASE("Malformed identity")
    {
        manifest.id = "invalid deck\n";
        error = "Deck ID";
    }
    SUBCASE("29 cards")
    {
        REQUIRE(manifest.deck.DeleteCard("CS2_168", 1));
        error = "exactly 30";
    }

    CHECK_THROWS_WITH_AS(manifest.Validate(), doctest::Contains(error),
                         std::invalid_argument);
    CHECK_THROWS_WITH_AS(manifest.Fingerprint(), doctest::Contains(error),
                         std::invalid_argument);
}

TEST_CASE("[DeckManifest] - InvalidMetadataRejectedBeforeSearch")
{
    const auto& manifest = GetSupportedDeckManifest("fixed_deck_mirror_v1");

    FixedDeckInformationSet information;
    information.actingPlayer = PlayerType::PLAYER1;
    information.config = FixedDeckMirrorConfig(information.actingPlayer);

    Random::engine_type random(1129);

    // Flamestrike is unique to the Mage list, so only one seat is invalid.
    auto* card = information.config.player1Deck.back();
    const auto original = std::exchange(card->dbfID, 0);
    const auto error = "Fixed decks require known card metadata";

    CHECK_THROWS_WITH_AS(manifest.Validate(), error, std::invalid_argument);
    CHECK_THROWS_WITH_AS(manifest.Fingerprint(), error, std::invalid_argument);
    CHECK_THROWS_WITH_AS(SampleDeterminization(information, random), error,
                         std::invalid_argument);

    DeckMatchup matchup{ manifest.id, "wild_warrior_minions_v1" };
    CHECK_THROWS_WITH_AS(matchup.MakeGameConfig(information.actingPlayer),
                         error, std::invalid_argument);

    std::swap(matchup.player1DeckID, matchup.player2DeckID);
    CHECK_THROWS_WITH_AS(matchup.MakeGameConfig(information.actingPlayer),
                         error, std::invalid_argument);

    card->dbfID = original;

    CHECK_NOTHROW(manifest.Validate());
}

TEST_CASE("[DeckManifest] - RejectsCardsUnsupportedByObservation")
{
    const auto& manifest = GetSupportedDeckManifest("fixed_deck_mirror_v1");

    auto config = FixedDeckMirrorConfig(PlayerType::PLAYER1);
    config.doShuffle = false;

    auto* card = config.player1Deck.front();
    const auto original = card->gameTags;

    for (const auto tag : { GameTag::REBORN, GameTag::DORMANT,
                            GameTag::UNTOUCHABLE, GameTag::SPELLPOWER_NATURE })
    {
        CAPTURE(tag);

        card->gameTags[tag] = 1;

        CHECK_NOTHROW(manifest.deck.ValidateConstruction());
        CHECK_THROWS_WITH_AS(manifest.Validate(), "Unsupported fixed-deck card",
                             std::invalid_argument);
        CHECK_THROWS_AS(EncodeObservation(ReplayGame(config, 1129).GetGame()),
                        std::invalid_argument);

        card->gameTags = original;
    }

    CHECK_NOTHROW(manifest.Validate());
}

TEST_CASE("[DeckManifest] - LegalDecksOutsideRLSupport")
{
    auto manifest = GetSupportedDeckManifest("fixed_deck_mirror_v1");
    std::string error;

    SUBCASE("Unsupported extra draws")
    {
        REQUIRE(manifest.deck.DeleteCard("CS2_168", 2));
        REQUIRE(manifest.deck.AddCard("CS2_023", 2));  // Arcane Intellect
        error = "Unsupported RL deck card: CS2_023";
    }
    SUBCASE("Legal Prince Renathal deck exceeds RL capacity")
    {
        manifest.deck = DeckCode::Decode(
            "AAEBAf0EAkOX7wQTKVqzAb8B2AGhArsC7gT7BIgF4wXsB54J2QraCvkK9QyWDZcNAA"
            "==");
        error = "Unsupported RL deck size: 40";
    }
    SUBCASE("Preset decks require a deck generator")
    {
        manifest.deck = DeckCode::Decode("AAEBAb+RAwGtigMAAA==");
        error = "Unsupported RL deck size: 1";
    }
    SUBCASE("Unsupported secret")
    {
        REQUIRE(manifest.deck.DeleteCard("CS2_168", 2));
        REQUIRE(manifest.deck.AddCard("EX1_287", 2));  // Counterspell
        error = "Unsupported RL deck card: EX1_287";
    }
    SUBCASE("Unsupported hero power")
    {
        manifest.deck = Deck(FormatType::WILD, CardClass::WARLOCK);

        for (const auto& cardID :
             GetSupportedDeckManifest("wild_warrior_minions_v1")
                 .deck.GetCardIDs())
        {
            REQUIRE(manifest.deck.AddCard(cardID, 1));
        }

        error = "class/format combination";
    }

    REQUIRE_NOTHROW(manifest.deck.ValidateConstruction());
    CHECK_THROWS_WITH_AS(manifest.Validate(), doctest::Contains(error),
                         std::invalid_argument);
    CHECK_THROWS_WITH_AS(manifest.Fingerprint(), doctest::Contains(error),
                         std::invalid_argument);
}

TEST_CASE(
    "[DeckManifest] - CuratedDecksSupportEngineObservationActionsAndSearch")
{
    for (const auto& manifest : GetSupportedDeckManifests())
    {
        for (const auto starter : { PlayerType::PLAYER1, PlayerType::PLAYER2 })
        {
            CAPTURE(manifest.id);
            CAPTURE(starter);
            REQUIRE_NOTHROW(manifest.Validate());

            const auto& deck = manifest.deck;

            const DeckMatchup matchup{ manifest.id, manifest.id };
            const auto config = matchup.MakeGameConfig(starter);

            ReplayGame game(config, 1129);

            FixedDeckInformationSet information;
            information.config = config;
            information.actingPlayer = starter;

            // Include the class-specific hero power in the replayed history.
            const auto heroPower = PolicySchema::HERO_POWER +
                                   (deck.GetClass() == CardClass::MAGE ? 9 : 0);

            for (const auto index :
                 { PolicySchema::END_TURN, PolicySchema::END_TURN, heroPower })
            {
                const PolicyActions policy(game.GetGame());

                game.ApplyAction(policy.Decode(index));
                information.history.push_back(
                    EncodePublicAction(game.GetGame(), index));
            }

            information.observation = EncodeObservation(game.GetGame());

            const auto seat = starter == PlayerType::PLAYER1 ? 0 : 1;

            for (std::size_t slot = 0; slot < 5; ++slot)
            {
                information.knownDraws[seat][slot] =
                    information.observation
                        .hand[slot][ObservationSchema::CARD_ID];
            }

            UniformEvaluator evaluator;
            const auto search =
                SearchInformationSet(information, evaluator, { 4, 2 }, 1129);

            REQUIRE(search.GetRootAction().has_value());
            CHECK_EQ(search.visitCount, 4u);

            const PolicyActions opening(game.GetGame());

            CHECK_NOTHROW(opening.Decode(*search.GetRootAction()));

            // Exercise every decision through ordinary play, including fatigue.
            for (std::size_t decision = 0;
                 decision < 512 &&
                 game.GetOutcome(PlayerType::PLAYER1) == PlayState::PLAYING;
                 ++decision)
            {
                CHECK_NOTHROW(EncodeObservation(game.GetGame()));

                const PolicyActions policy(game.GetGame());
                const auto& mask = policy.GetLegalMask();
                const auto play = std::find(mask.begin() + 1, mask.end(), 1);
                const auto index =
                    play == mask.end()
                        ? PolicySchema::END_TURN
                        : static_cast<std::size_t>(play - mask.begin());

                game.ApplyAction(policy.Decode(index));
            }

            CHECK_NE(game.GetOutcome(PlayerType::PLAYER1), PlayState::PLAYING);
        }
    }
}

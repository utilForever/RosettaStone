// Copyright (c) 2026 Chris Ohk

#define DOCTEST_CONFIG_NO_SHORT_MACRO_NAMES
#include <doctest/doctest.h>

#include <c10/util/Exception.h>
#include <nlohmann/json.hpp>

#include <Rosetta/PlayMode/Decks/DeckManifest.hpp>
#include <RosettaRL/ArtifactUtils.hpp>
#include <RosettaRL/Suites.hpp>

#include <fstream>
#include <iterator>
#include <limits>

#include "TemporaryArtifact.hpp"

using namespace RosettaStone::RL;
using namespace RosettaStone::RL::Utils;
using Json = nlohmann::json;

DOCTEST_TEST_CASE("[Suites] - RejectsReorderedDecksWithUnchangedFingerprints")
{
    using RosettaStone::PlayMode::GetSupportedDeckManifest;

    const auto& decks = SuiteManifest().at("decks");
    auto mage = GetSupportedDeckManifest("fixed_deck_mirror_v1");
    auto warrior = GetSupportedDeckManifest("wild_warrior_minions_v1");

    DOCTEST_SUBCASE("Training and validation deck")
    {
        DOCTEST_REQUIRE(mage.deck.DeleteCard("CS2_029", 2));
        DOCTEST_REQUIRE(mage.deck.AddCard("CS2_029", 2));
    }
    DOCTEST_SUBCASE("Held-out deck")
    {
        DOCTEST_REQUIRE(warrior.deck.DeleteCard("CS2_231", 2));
        DOCTEST_REQUIRE(warrior.deck.AddCard("CS2_231", 2));
    }

    DOCTEST_CHECK_EQ(decks.at(mage.id), mage.Fingerprint());
    DOCTEST_CHECK_EQ(decks.at(warrior.id), warrior.Fingerprint());
    DOCTEST_CHECK_THROWS_WITH_AS(CheckSuiteDecks(decks, mage, warrior),
                                 doctest::Contains("deck order"), c10::Error);
}

DOCTEST_TEST_CASE("[Suites] - KeepsV1FixedAndRejectsOverlap")
{
    auto manifest = SuiteManifest();
    const char* expected = "Overlapping suite seed";
    auto& final = manifest["final_v1"]["settings"];
    auto& validation = manifest["validation_v1"]["settings"];

    DOCTEST_SUBCASE("Tuning search seed reused for a final game")
    {
        final["seeds"][1]["game_seed"] = validation["seeds"][0]["search_seed"];
    }
    DOCTEST_SUBCASE("Second training episode reused for validation")
    {
        validation["seeds"][0]["game_seed"] = 41001;
    }
    DOCTEST_SUBCASE("Second replay batch seed reused for final search")
    {
        final["seeds"][0]["search_seed"] = 44001;
    }
    DOCTEST_SUBCASE("Held-out deck leaks into validation")
    {
        validation["matchup"] = final["matchup"];
        expected = "Suite must hold out";
    }
    DOCTEST_SUBCASE("Deck composition changed")
    {
        manifest["decks"]["wild_warrior_minions_v1"] = "changed";
        expected = "Missing or changed suite deck";
    }
    DOCTEST_SUBCASE("A later build changed the final search budget")
    {
        final["simulations"] = 2;
        expected = "Suite v1 manifest changed";
    }

    DOCTEST_CHECK_THROWS_WITH_AS(CheckSuiteManifest(manifest),
                                 doctest::Contains(expected), c10::Error);
}

DOCTEST_TEST_CASE("[ArtifactUtils] - ValidatesNumericTypesAndBounds")
{
    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    DOCTEST_CHECK_EQ(Integer({ { "seed", maximum } }, "seed", 0, maximum),
                     maximum);
    DOCTEST_CHECK_EQ(Integer({ { "seed", 0 } }, "seed", 0, maximum), 0);

    for (const auto& value :
         Json::array({ true, false, -1, 1.0, "1", nullptr }))
    {
        DOCTEST_CHECK_THROWS_WITH_AS(
            Integer({ { "seed", value } }, "seed", 0, maximum),
            doctest::Contains("seed must be an integer"), c10::Error);
    }

    DOCTEST_CHECK_THROWS_AS(Integer({ { "seed", maximum } }, "seed", 0, 42),
                            c10::Error);
    DOCTEST_CHECK_THROWS_AS(Integer({ { "seed", 0 } }, "seed", 1, maximum),
                            c10::Error);
    DOCTEST_CHECK_THROWS_AS(Integer(Json::object(), "seed", 0, maximum),
                            Json::out_of_range);

    DOCTEST_CHECK_EQ(Real({ { "fraction", 0 } }, "fraction", 0.0, 1.0), 0.0);
    DOCTEST_CHECK_EQ(Real({ { "fraction", 1.0 } }, "fraction", 0.0, 1.0), 1.0);

    for (const auto& value :
         Json::array({ true, "0.5", nullptr, -0.1, 1.1,
                       std::numeric_limits<double>::infinity(),
                       std::numeric_limits<double>::quiet_NaN() }))
    {
        DOCTEST_CHECK_THROWS_WITH_AS(
            Real({ { "fraction", value } }, "fraction", 0.0, 1.0),
            doctest::Contains("fraction"), c10::Error);
    }
}

DOCTEST_TEST_CASE("[ArtifactUtils] - ReadsObjectsAndKeepsExplicitDefaults")
{
    const Tests::TemporaryArtifact file;
    const Json defaults = { { "seed", 42 }, { "weights", nullptr } };

    WriteJson(file.path, Json::object());
    DOCTEST_CHECK(ReadConfig(file.path, defaults, "iteration") == defaults);

    WriteJson(file.path, { { "seed", 7 } });
    const Json expected = { { "seed", 7 }, { "weights", nullptr } };
    DOCTEST_CHECK(ReadConfig(file.path, defaults, "arena") == expected);

    WriteJson(file.path, { { "typo", 7 } });
    DOCTEST_CHECK_THROWS_WITH_AS(
        ReadConfig(file.path, defaults, "promotion"),
        doctest::Contains("Unknown promotion setting: typo"), c10::Error);

    for (const auto& value : Json::array({ Json::array(), nullptr, true, 1 }))
    {
        WriteJson(file.path, value);
        DOCTEST_CHECK_THROWS_WITH_AS(
            ReadConfig(file.path, defaults, "arena"),
            doctest::Contains("arena config must be a JSON object"),
            c10::Error);
    }

    WriteBytes(file.path, "{\"seed\":");
    DOCTEST_CHECK_THROWS_AS(ReadConfig(file.path, defaults, "iteration"),
                            Json::parse_error);
    DOCTEST_CHECK_THROWS_WITH_AS(
        ReadJson(file.path / "missing.json", "candidate manifest"),
        doctest::Contains("Cannot open candidate manifest"), c10::Error);
}

DOCTEST_TEST_CASE("[ArtifactUtils] - RoundTripsUtf8PathsAndJsonBytes")
{
    namespace fs = std::filesystem;

    Tests::TemporaryArtifact file;
    file.path = fs::canonical(file.path.parent_path()) / file.path.filename();
    file.path += fs::path(u8"-\uD55C\uAE00.json");

    const auto path = PathText(file.path);
    DOCTEST_CHECK(Utf8Path(path) == file.path);
    DOCTEST_CHECK(ReadPath(path, file.path.parent_path()) == file.path);
    DOCTEST_CHECK(ReadPath(PathText(file.path.filename()),
                           file.path.parent_path()) == file.path);
    DOCTEST_CHECK(ReadPath(path + "/", file.path.parent_path()) == file.path);
    DOCTEST_CHECK(ReadPath(PathText(file.path.root_path()),
                           file.path.parent_path()) == file.path.root_path());

    for (const auto& value : Json::array({ "", nullptr, 1, true }))
    {
        DOCTEST_CHECK_THROWS_WITH_AS(
            ReadPath(value, file.path.parent_path()),
            doctest::Contains("Artifact paths must be nonempty strings"),
            c10::Error);
    }

    const Json document = { { "path", path }, { "version", 1 } };

    WriteJson(file.path, document);
    DOCTEST_CHECK(ReadJson(file.path, "artifact") == document);

    {
        std::ifstream input(file.path, std::ios::binary);
        const std::string bytes(std::istreambuf_iterator<char>(input), {});

        DOCTEST_CHECK_EQ(bytes, document.dump(2) + "\n");
    }

    DOCTEST_CHECK_THROWS_AS(WriteJson(file.path / "blocked.json", document),
                            std::ios::failure);
    DOCTEST_CHECK(ReadJson(file.path, "artifact") == document);
}

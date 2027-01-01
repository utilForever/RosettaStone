// Copyright (c) 2026 Chris Ohk

#include <RosettaRL/Suites.hpp>

#include <Rosetta/Common/Fnv1a64.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>
#include <Rosetta/PlayMode/Decks/DeckManifest.hpp>
#include <RosettaRL/ArtifactUtils.hpp>

#include <c10/util/Exception.h>
#include <nlohmann/json.hpp>

#include <limits>
#include <set>

#include "SuiteManifest.hpp"

namespace RosettaStone::RL
{
using Json = nlohmann::json;

void CheckSuiteDecks(const Json& decks, const PlayMode::DeckManifest& first,
                     const PlayMode::DeckManifest& second)
{
    for (const auto* deck : { &first, &second })
    {
        TORCH_CHECK(decks.contains(deck->id) &&
                        decks.at(deck->id) == deck->Fingerprint(),
                    "Missing or changed suite deck: ", deck->id);
    }

    // Fingerprints ignore insertion order, but seeded shuffles depend on it.
    const auto order =
        Json::array({ first.deck.GetCardIDs(), second.deck.GetCardIDs() });
    TORCH_CHECK(Fnv1a64(order.dump()) == 11604092567112929785ULL,
                "Suite v1 deck order changed. Use a new suite version.");
}

void CheckSuiteManifest(const Json& manifest)
{
    using Utils::Integer;

    constexpr auto maxSeed = std::numeric_limits<std::uint32_t>::max();

    Integer(manifest, "format_version", 1, 1);

    const auto& training = manifest.at("training_v1").at("settings");
    const auto& validation = manifest.at("validation_v1").at("settings");
    const auto& final = manifest.at("final_v1").at("settings");
    const auto& matchup = training.at("matchup");
    const auto& heldOut = final.at("matchup");
    TORCH_CHECK(validation.at("matchup") == matchup &&
                    matchup.at("player1") == matchup.at("player2") &&
                    heldOut.at("player1") == matchup.at("player1") &&
                    heldOut.at("player2") != matchup.at("player2"),
                "Suite must hold out the second final deck until evaluation");

    const auto deck = [&heldOut](const char* seat) -> const auto& {
        return PlayMode::GetSupportedDeckManifest(
            heldOut.at(seat).get_ref<const std::string&>());
    };
    CheckSuiteDecks(manifest.at("decks"), deck("player1"), deck("player2"));

    // Include each incremented seed and catch reuse across seed roles too.
    std::set<std::uint64_t> seeds;
    const auto reserve = [&seeds](std::uint64_t seed) {
        TORCH_CHECK(seeds.insert(seed).second,
                    "Overlapping suite seed: ", seed);
    };

    reserve(Integer(training, "training_seed", 0, maxSeed));

    for (const char* key : { "game_seed", "search_seed", "replay_seed" })
    {
        const auto count =
            Integer(training,
                    std::string_view(key) == "replay_seed" ? "training_steps"
                                                           : "episodes",
                    1, maxSeed);
        const auto base = Integer(training, key, 0, maxSeed - count + 1);

        for (std::uint64_t i = 0; i < count; ++i)
        {
            reserve(base + i);
        }
    }

    for (const auto* settings : { &validation, &final })
    {
        const auto& pairs = settings->at("seeds");
        TORCH_CHECK(pairs.is_array() && !pairs.empty(), "Missing suite seeds");

        for (const auto& pair : pairs)
        {
            reserve(Integer(pair, "game_seed", 0, maxSeed));
            reserve(Integer(pair, "search_seed", 0, maxSeed));
        }
    }

    // A later build must use the protocol fixed before candidate selection.
    TORCH_CHECK(Fnv1a64(manifest.dump()) == 3677623546123487624ULL,
                "Suite v1 manifest changed. Use a new suite version.");
}

const Json& SuiteManifest()
{
    static const auto manifest = [] {
        auto value = Json::parse(SUITE_MANIFEST);
        CheckSuiteManifest(value);
        return value;
    }();
    return manifest;
}

void ApplySuite(Json& config, std::string_view kind)
{
    const auto& id = config.at("suite");
    TORCH_CHECK(
        (kind == "iteration" && id == "training_v1") ||
            (kind == "comparison" && id == "validation_v1") ||
            (kind == "arena" && (id == "validation_v1" || id == "final_v1")),
        "Invalid suite for ", kind, ": ", id.dump());

    const auto& suite = SuiteManifest().at(id.get<std::string>());

    for (const auto& [key, value] : suite.at("settings").items())
    {
        if (const auto it = config.find(key); it != config.end())
        {
            const bool matches = value.is_number_float()
                                     ? it->is_number() && *it == value
                                     : it->dump() == value.dump();
            TORCH_CHECK(matches, "Cannot override suite setting: ", key);
        }

        config[key] = value;
    }
}

void CheckTrainingEpisode(const PlayMode::EpisodeProvenance& episode)
{
    const auto& training = SuiteManifest().at("training_v1").at("settings");
    const auto& matchup = training.at("matchup");
    const auto index =
        episode.gameSeed - training.at("game_seed").get<std::uint32_t>();
    TORCH_CHECK(episode.trainingSuite == "training_v1" && !episode.sampling &&
                    episode.startPlayer == PlayMode::PlayerType::PLAYER1 &&
                    matchup.at("player1") == episode.matchup.player1DeckID &&
                    matchup.at("player2") == episode.matchup.player2DeckID &&
                    index < training.at("episodes").get<std::uint32_t>() &&
                    episode.searchSeed ==
                        training.at("search_seed").get<std::uint32_t>() + index,
                "Episode is outside the training suite");
}

void CheckSelectionSuite(const Json& manifest, const Json& arena)
{
    const auto& config = manifest.at("config");

    if (!config.contains("suite") && !manifest.contains("suite_manifest") &&
        !arena.contains("suite"))
    {
        return;
    }

    TORCH_CHECK(
        config.contains("suite") && manifest.contains("suite_manifest") &&
            manifest.at("suite_manifest").dump() == SuiteManifest().dump(),
        "Missing or changed training suite manifest");

    auto resolved = config;

    ApplySuite(resolved, "iteration");
    TORCH_CHECK(resolved == config, "Incomplete training suite settings");

    const auto steps = config.at("training_steps").get<std::uint32_t>();
    const auto seed = config.at("replay_seed").get<std::uint32_t>();
    const auto& batches = manifest.at("batch_seeds");
    TORCH_CHECK(batches.is_array() && batches.size() == steps,
                "Incomplete training suite batch seeds");

    for (std::uint32_t i = 0; i < steps; ++i)
    {
        TORCH_CHECK(batches[i].is_number_integer() && batches[i] == seed + i,
                    "Inconsistent training suite batch seed");
    }

    TORCH_CHECK(arena.contains("suite") && arena.at("suite") == "validation_v1",
                "Candidate selection requires the validation_v1 suite");
}
}  // namespace RosettaStone::RL

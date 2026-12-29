// Copyright (c) 2026 Chris Ohk

#include <RosettaRL/ArenaEvaluation.hpp>

#include <ATen/Parallel.h>
#include <nlohmann/json.hpp>

#include <Rosetta/PlayMode/Agents/Arena.hpp>
#include <RosettaRL/ArtifactUtils.hpp>
#include <RosettaRL/ModelEvaluator.hpp>
#include <RosettaRL/Suites.hpp>

#include <limits>
#include <memory>
#include <utility>

namespace RosettaStone::RL
{
namespace
{
namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace Utils;
using namespace PlayMode;

Json ReadConfig(const fs::path& path)
{
    auto config = Utils::ReadConfig(path,
                                    { { "candidate", nullptr },
                                      { "incumbent", nullptr },
                                      { "matchup", nullptr },
                                      { "matchup_sampling", nullptr },
                                      { "seeds", Json::array() },
                                      { "simulations", 32 },
                                      { "max_depth", 8 },
                                      { "max_decisions", 512 },
                                      { "exploration", 1.0 },
                                      { "start_player", 1 } },
                                    "arena");

    for (const char* key : { "candidate", "incumbent" })
    {
        auto& value = config[key];

        if (!value.is_null())
        {
            TORCH_CHECK(value.is_string() &&
                            !value.get_ref<const std::string&>().empty(),
                        key, " must be a nonempty weights path or null");

            const auto modelPath =
                fs::canonical(fs::absolute(path).parent_path() /
                              Utf8Path(value.get_ref<const std::string&>()));
            value = PathText(modelPath);
        }
    }

    const auto& seeds = config["seeds"];
    TORCH_CHECK(seeds.is_array() && !seeds.empty(),
                "Arena seeds must be a nonempty array");

    for (const auto& seed : seeds)
    {
        TORCH_CHECK(seed.is_object() && seed.size() == 2 &&
                        seed.contains("game_seed") &&
                        seed.contains("search_seed"),
                    "Each arena seed requires game_seed and search_seed");

        for (const char* key : { "game_seed", "search_seed" })
        {
            Integer(seed, key, 0, std::numeric_limits<unsigned int>::max());
        }
    }

    constexpr auto maxSize = std::numeric_limits<std::size_t>::max();

    Integer(config, "simulations", 2, maxSize);
    Integer(config, "max_depth", 1, maxSize);
    Integer(config, "max_decisions", 1, maxSize);
    Integer(config, "start_player", 1, 2);

    Real(config, "exploration", 0.0, std::numeric_limits<double>::max());

    return config;
}

std::unique_ptr<BatchedEvaluator> LoadEvaluator(const Json& weights)
{
    if (weights.is_null())
    {
        return std::make_unique<UniformEvaluator>();
    }

    PolicyValueNetwork model;
    model->to(torch::kCPU, torch::kFloat32);
    model->LoadWeights(Utf8Path(weights.get<std::string>()));

    return std::make_unique<ModelEvaluator>(std::move(model));
}
}  // namespace

std::string RunArenaEvaluation(const std::filesystem::path& configPath)
{
    auto config = ReadConfig(configPath);

    ArenaConfig arena;
    arena.matchup = ReadMatchup(config, arena.matchupSampling);

    at::set_num_threads(1);

    auto candidate = LoadEvaluator(config["candidate"]);
    auto incumbent = LoadEvaluator(config["incumbent"]);

    arena.startPlayer = config["start_player"].get<int>() == 1
                            ? PlayerType::PLAYER1
                            : PlayerType::PLAYER2;
    arena.searchLimits = { config["simulations"].get<std::size_t>(),
                           config["max_depth"].get<std::size_t>() };
    arena.maxDecisions = config["max_decisions"].get<std::size_t>();
    arena.exploration = config["exploration"].get<double>();

    for (const auto& seed : config["seeds"])
    {
        arena.seeds.push_back({ seed["game_seed"].get<unsigned int>(),
                                seed["search_seed"].get<unsigned int>() });
    }

    const auto result = RunArena(arena, *candidate, *incumbent);
    const auto& matchup = arena.matchup;
    const auto fixture = arena.matchupSampling ? "sampled_matchup_v1"
                         : matchup.player1DeckID == matchup.player2DeckID
                             ? matchup.player1DeckID
                             : "fixed_deck_matchup_v1";
    Json report = {
        { "format_version", 2 },        { "fixture", fixture },
        { "config", config },           { "root_noise", false },
        { "temperature", 0.0 },         { "wins", result.GetWins() },
        { "draws", result.GetDraws() }, { "losses", result.GetLosses() },
        { "score", result.GetScore() }, { "games", Json::array() }
    };

    if (config.contains("suite"))
    {
        report["suite_manifest"] = SuiteManifest();
    }

    for (const auto& game : result.games)
    {
        report["games"].push_back(
            { { "game_seed", game.seed.gameSeed },
              { "search_seed", game.seed.searchSeed },
              { "provenance", game.provenance.ToJson() },
              { "candidate_seat",
                game.candidateSeat == PlayerType::PLAYER1 ? 1 : 2 },
              { "outcome", game.outcome == PlayState::WON    ? "win"
                           : game.outcome == PlayState::TIED ? "draw"
                                                             : "loss" },
              { "decisions", game.decisions } });
    }

    return report.dump(2) + "\n";
}
}  // namespace RosettaStone::RL

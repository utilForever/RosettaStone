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

Json ReadArenaConfig(const fs::path& path, std::string_view kind)
{
    Json defaults = {
        { "matchup", nullptr },     { "matchup_sampling", nullptr },
        { "seeds", Json::array() }, { "simulations", 32 },
        { "max_depth", 8 },         { "max_decisions", 512 },
        { "exploration", 1.0 },     { "start_player", 1 }
    };

    if (kind == "comparison")
    {
        defaults["candidate_manifest"] = nullptr;
        defaults["previous_manifests"] = Json::array();
    }
    else
    {
        defaults["candidate"] = nullptr;
        defaults["incumbent"] = nullptr;
    }

    auto config = Utils::ReadConfig(path, std::move(defaults), kind);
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

PolicyValueNetwork LoadModel(const fs::path& weights)
{
    PolicyValueNetwork model;

    model->to(torch::kCPU, torch::kFloat32);
    model->LoadWeights(weights);

    return model;
}

std::unique_ptr<BatchedEvaluator> LoadEvaluator(const Json& weights)
{
    if (weights.is_null())
    {
        return std::make_unique<UniformEvaluator>();
    }

    return std::make_unique<ModelEvaluator>(
        LoadModel(Utf8Path(weights.get<std::string>())));
}

ArenaConfig MakeArena(Json& config)
{
    ArenaConfig arena;
    arena.matchup = ReadMatchup(config, arena.matchupSampling);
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

    return arena;
}

Json ArenaReport(const ArenaConfig& arena, const Json& config, int version)
{
    const auto& matchup = arena.matchup;
    const auto fixture = arena.matchupSampling ? "sampled_matchup_v1"
                         : matchup.player1DeckID == matchup.player2DeckID
                             ? matchup.player1DeckID
                             : "fixed_deck_matchup_v1";
    Json report = { { "format_version", version },
                    { "fixture", fixture },
                    { "config", config },
                    { "root_noise", false },
                    { "temperature", 0.0 } };

    if (config.contains("suite"))
    {
        report["suite_manifest"] = SuiteManifest();
    }

    return report;
}

Json GameResults(const ArenaResult& result)
{
    Json report = { { "wins", result.GetWins() },
                    { "draws", result.GetDraws() },
                    { "losses", result.GetLosses() },
                    { "score", result.GetScore() },
                    { "games", Json::array() } };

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

    return report;
}
}  // namespace

std::string RunArenaEvaluation(const std::filesystem::path& configPath)
{
    auto config = ReadArenaConfig(configPath, "arena");
    const auto base = fs::absolute(configPath).parent_path();

    for (const char* key : { "candidate", "incumbent" })
    {
        auto& value = config[key];

        if (!value.is_null())
        {
            TORCH_CHECK(value.is_string() &&
                            !value.get_ref<const std::string&>().empty(),
                        key, " must be a nonempty weights path or null");

            value = PathText(fs::canonical(
                base / Utf8Path(value.get_ref<const std::string&>())));
        }
    }

    const auto arena = MakeArena(config);

    at::set_num_threads(1);

    auto candidate = LoadEvaluator(config["candidate"]);
    auto incumbent = LoadEvaluator(config["incumbent"]);

    auto report = ArenaReport(arena, config, 2);
    report.update(GameResults(RunArena(arena, *candidate, *incumbent)));

    return report.dump(2) + "\n";
}
}  // namespace RosettaStone::RL

// Copyright (c) 2026 Chris Ohk

#include <RosettaRL/ArenaEvaluation.hpp>

#include <ATen/Parallel.h>
#include <nlohmann/json.hpp>

#include <Rosetta/PlayMode/Agents/Arena.hpp>
#include <RosettaRL/ModelEvaluator.hpp>

#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <memory>
#include <utility>

namespace RosettaStone::RL
{
namespace
{
namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace PlayMode;

fs::path Utf8Path(const std::string& text)
{
    return fs::path(std::u8string(text.begin(), text.end()));
}

std::uint64_t Integer(const Json& config, const char* key,
                      std::uint64_t minimum, std::uint64_t maximum)
{
    const auto& value = config.at(key);
    TORCH_CHECK(value.is_number_integer() && (value.is_number_unsigned() ||
                                              value.get<std::int64_t>() >= 0),
                key, " must be an integer in [", minimum, ", ", maximum, "]");

    const auto number = value.get<std::uint64_t>();
    TORCH_CHECK(number >= minimum && number <= maximum, key,
                " must be an integer in [", minimum, ", ", maximum, "]");

    return number;
}

Json ReadConfig(const fs::path& path)
{
    std::ifstream input(path);
    TORCH_CHECK(input.is_open(), "Cannot open arena config: ", path);

    const auto provided = Json::parse(input);
    TORCH_CHECK(provided.is_object(), "Arena config must be an object");

    Json config = { { "candidate", nullptr },   { "incumbent", nullptr },
                    { "seeds", Json::array() }, { "simulations", 32 },
                    { "max_depth", 8 },         { "max_decisions", 512 },
                    { "exploration", 1.0 },     { "start_player", 1 } };

    for (const auto& [key, value] : provided.items())
    {
        TORCH_CHECK(config.contains(key), "Unknown arena setting: ", key);
        config[key] = value;
    }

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
            const auto text = modelPath.generic_u8string();

            value = std::string(text.begin(), text.end());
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

    TORCH_CHECK(config["exploration"].is_number(),
                "exploration must be a number");

    const auto exploration = config["exploration"].get<double>();
    TORCH_CHECK(std::isfinite(exploration) && exploration >= 0.0,
                "exploration must be finite and nonnegative");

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
    const auto config = ReadConfig(configPath);

    at::set_num_threads(1);

    auto candidate = LoadEvaluator(config["candidate"]);
    auto incumbent = LoadEvaluator(config["incumbent"]);

    ArenaConfig arena;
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
    Json report = {
        { "format_version", 1 },        { "fixture", "fixed_deck_mirror_v1" },
        { "config", config },           { "root_noise", false },
        { "temperature", 0.0 },         { "wins", result.GetWins() },
        { "draws", result.GetDraws() }, { "losses", result.GetLosses() },
        { "score", result.GetScore() }, { "games", Json::array() }
    };

    for (const auto& game : result.games)
    {
        report["games"].push_back(
            { { "game_seed", game.seed.gameSeed },
              { "search_seed", game.seed.searchSeed },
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

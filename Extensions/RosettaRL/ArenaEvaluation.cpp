// Copyright (c) 2026 Chris Ohk

#include <RosettaRL/ArenaEvaluation.hpp>

#include <ATen/CPUGeneratorImpl.h>
#include <ATen/Parallel.h>
#include <c10/core/DefaultDtype.h>
#include <c10/util/ScopeExit.h>
#include <nlohmann/json.hpp>

#include <Rosetta/PlayMode/Agents/Arena.hpp>
#include <RosettaRL/ArtifactUtils.hpp>
#include <RosettaRL/ModelEvaluator.hpp>
#include <RosettaRL/Suites.hpp>

#include <algorithm>
#include <chrono>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <utility>

namespace RosettaStone::RL
{
namespace
{
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using Evaluators =
    std::map<std::string, std::unique_ptr<PlayMode::BatchedEvaluator>>;
using Json = nlohmann::json;
using Seconds = std::chrono::duration<double>;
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

bool SameWeights(const PolicyValueNetwork& left,
                 const PolicyValueNetwork& right)
{
    return std::ranges::equal(
        left->parameters(), right->parameters(),
        [](const auto& a, const auto& b) { return torch::equal(a, b); });
}

// A checksummed snapshot can still come from a previous training run.
void CheckSeededInitialization(const PolicyValueNetwork& initial,
                               std::uint32_t seed)
{
    auto generator = at::detail::getDefaultCPUGenerator();
    const auto dtype = c10::get_default_dtype();
    const auto restore =
        c10::make_scope_exit([&] { c10::set_default_dtype(dtype); });

    generator.set_current_seed(seed);

    c10::set_default_dtype(caffe2::TypeMeta::Make<float>());
    TORCH_CHECK(SameWeights(initial, PolicyValueNetwork{}),
                "Stored initial weights disagree with training_seed");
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

Json TrainingCost(const Json& manifest,
                  std::optional<std::uint64_t> interactions)
{
    if (manifest.contains("compute"))
    {
        return manifest.at("compute");
    }

    // Older v2 runs can recover sample counts but have no wall clock data.
    TORCH_CHECK(interactions, "Missing generated episodes and compute");
    return { { "training_samples", CheckTrainingBudget(manifest.at("config")) },
             { "environment_interactions", *interactions },
             { "elapsed_seconds", nullptr },
             { "training_seconds", nullptr } };
}

Json LoadAgents(Json& config, const fs::path& base, Evaluators& evaluators)
{
    Json agents = { { "uniform_policy_v1", { { "weights", nullptr } } } };

    evaluators["uniform_policy_v1"] = std::make_unique<UniformEvaluator>();
    std::set<fs::path> weights;
    PolicyValueNetwork startingModel{ nullptr };

    const auto add = [&](const std::string& name, Json& file) {
        const auto path = ReadPath(file, base);

        file = PathText(path);

        const auto manifest = ReadJson(path, "candidate manifest");
        const auto root = path.parent_path();
        const auto interactions = CheckCandidateManifest(manifest, root);
        CheckSelectionSuite(manifest, config);

        const auto& training = manifest.at("config");
        const auto candidate = ReadPath(manifest.at("candidate"), root);
        const auto output = ReadPath(training.at("output_dir"), root);
        TORCH_CHECK(candidate == output / "candidate.pt" &&
                        weights.insert(candidate).second,
                    "Inconsistent or duplicate candidate path");

        agents[name] = { { "weights", PathText(candidate) },
                         { "manifest", file },
                         { "trainer", manifest.at("trainer") },
                         { "config", training },
                         { "compute", TrainingCost(manifest, interactions) } };

        CheckWeightChecksum(manifest, "candidate", candidate);

        auto model = LoadModel(candidate);

        evaluators[name] = std::make_unique<ModelEvaluator>(model);

        if (agents.contains("initialized"))
        {
            return;
        }

        // best_model can be replaced after training. Check the snapshot.
        if (startingModel)
        {
            TORCH_CHECK(SameWeights(startingModel, model),
                        "Previous checkpoint does not match starting weights");
        }

        const auto initial = ReadPath(manifest.at("initial_model"), root);
        TORCH_CHECK(initial == output / "initial.pt",
                    "Inconsistent initial model path");
        CheckWeightChecksum(manifest, "initial_model", initial);

        startingModel = LoadModel(initial);

        if (training.at("best_model").is_null())
        {
            CheckSeededInitialization(
                startingModel,
                training.at("training_seed").get<std::uint32_t>());

            agents["initialized"] = { { "weights", PathText(initial) },
                                      { "manifest", file },
                                      { "training_seed",
                                        training.at("training_seed") } };
            evaluators["initialized"] =
                std::make_unique<ModelEvaluator>(startingModel);
        }
    };

    add("trained", config["candidate_manifest"]);

    auto& previous = config["previous_manifests"];
    TORCH_CHECK(previous.is_array(), "previous_manifests must be an array");

    for (std::size_t i = 0; i < previous.size(); ++i)
    {
        add("previous_" + std::to_string(i + 1), previous[i]);
    }

    TORCH_CHECK(agents.contains("initialized"),
                "Include a manifest with a seeded initialization in "
                "previous_manifests when comparing a resumed candidate");

    return agents;
}

Json AgentCost(const ArenaAgentStats& stats, std::size_t simulations)
{
    return { { "mode", simulations ? "mcts" : "greedy_policy" },
             { "simulations_per_decision", simulations },
             { "decisions", stats.decisions },
             { "simulations", simulations * stats.decisions },
             { "decision_seconds", stats.decisionSeconds },
             { "mean_decision_ms",
               stats.decisions
                   ? Json(1000.0 * stats.decisionSeconds / stats.decisions)
                   : Json(nullptr) } };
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

std::string RunAgentComparison(const std::filesystem::path& configPath)
{
    const auto started = Clock::now();
    auto config = ReadArenaConfig(configPath, "comparison");
    auto arena = MakeArena(config);

    // Model construction consumes CPU randomness before loading the weights.
    auto generator = at::detail::getDefaultCPUGenerator();
    const auto state = generator.get_state();
    const auto threads = at::get_num_threads();
    const auto restore = c10::make_scope_exit([&] {
        generator.set_state(state);
        at::set_num_threads(threads);
    });

    at::set_num_threads(1);

    Evaluators evaluators;
    const auto agents =
        LoadAgents(config, fs::absolute(configPath).parent_path(), evaluators);

    auto report = ArenaReport(arena, config, 1);
    report["agents"] = agents;

    const auto compare = [&](std::string_view effect,
                             const std::string& candidate,
                             const std::string& incumbent) {
        arena.incumbentPolicyOnly = effect == "search";

        const auto start = Clock::now();
        const auto result = RunArena(arena, *evaluators.at(candidate),
                                     *evaluators.at(incumbent));
        const Seconds elapsed = Clock::now() - start;
        const auto budget = arena.searchLimits.maxSimulations;

        auto row = GameResults(result);
        row["effect"] = effect;
        row["candidate"] = candidate;
        row["incumbent"] = incumbent;
        row["compute"] = {
            { "elapsed_seconds", elapsed.count() },
            { "environment_interactions",
              result.candidate.decisions + result.incumbent.decisions },
            { "candidate", AgentCost(result.candidate, budget) },
            { "incumbent", AgentCost(result.incumbent,
                                     arena.incumbentPolicyOnly ? 0 : budget) }
        };

        report["comparisons"].push_back(std::move(row));
    };

    compare("initialization", "initialized", "uniform_policy_v1");
    compare("search", "initialized", "initialized");
    compare("search", "trained", "trained");
    compare("learning", "trained", "initialized");
    compare("baseline", "trained", "uniform_policy_v1");

    for (std::size_t i = 0; i < config["previous_manifests"].size(); ++i)
    {
        const auto previous = "previous_" + std::to_string(i + 1);

        compare("checkpoint", "trained", previous);
        compare("baseline", previous, "uniform_policy_v1");
    }

    report["elapsed_seconds"] = Seconds(Clock::now() - started).count();
    return report.dump(2) + "\n";
}
}  // namespace RosettaStone::RL

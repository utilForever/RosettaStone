// Copyright (c) 2026 Chris Ohk

#include <ATen/Parallel.h>
#include <c10/core/DefaultDtype.h>
#include <nlohmann/json.hpp>

#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlayReplay.hpp>
#include <RosettaRL/ArtifactUtils.hpp>
#include <RosettaRL/ModelEvaluator.hpp>
#include <RosettaRL/NativeTrainer.hpp>
#include <RosettaRL/Suites.hpp>
#include <RosettaRL/TrainingIteration.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <string>
#include <utility>

namespace RosettaStone::RL
{
namespace
{
namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace Utils;
using namespace PlayMode;

struct Float32Default
{
    const caffe2::TypeMeta previous = c10::get_default_dtype();

    Float32Default()
    {
        c10::set_default_dtype(caffe2::TypeMeta::Make<float>());
    }

    ~Float32Default()
    {
        c10::set_default_dtype(previous);
    }
};

Json ReadConfig(const fs::path& path)
{
    auto config = Utils::ReadConfig(path,
                                    { { "output_dir", nullptr },
                                      { "best_model", nullptr },
                                      { "matchup", nullptr },
                                      { "matchup_sampling", nullptr },
                                      { "replay_episodes", Json::array() },
                                      { "episodes", 1 },
                                      { "replay_capacity", 4096 },
                                      { "batch_size", 32 },
                                      { "training_steps", 1 },
                                      { "game_seed", 1081 },
                                      { "search_seed", 42 },
                                      { "replay_seed", 1081 },
                                      { "training_seed", 1081 },
                                      { "simulations", 32 },
                                      { "max_depth", 8 },
                                      { "max_decisions", 512 },
                                      { "exploration", 1.0 },
                                      { "root_noise_alpha", 0.3 },
                                      { "root_noise_fraction", 0.25 },
                                      { "temperature", 1.0 },
                                      { "temperature_turns", 30 } },
                                    "iteration");

    const auto base = fs::absolute(path).parent_path();

    config["output_dir"] = PathText(ReadPath(config["output_dir"], base));

    if (!config["best_model"].is_null())
    {
        config["best_model"] = PathText(ReadPath(config["best_model"], base));
    }

    TORCH_CHECK(config["replay_episodes"].is_array(),
                "replay_episodes must be an array of paths");

    for (auto& episode : config["replay_episodes"])
    {
        episode = PathText(ReadPath(episode, base));
    }

    constexpr auto maxSeed = std::numeric_limits<std::uint32_t>::max();
    constexpr auto maxSize = std::numeric_limits<std::size_t>::max();

    for (const char* key : { "episodes", "batch_size", "training_steps" })
    {
        Integer(config, key, 1, maxSeed);
    }

    for (const char* key : { "replay_capacity", "max_depth", "max_decisions" })
    {
        Integer(config, key, 1, maxSize);
    }

    Integer(config, "simulations", 2, maxSize);
    Integer(config, "temperature_turns", 0, maxSize);

    for (const char* key :
         { "game_seed", "search_seed", "replay_seed", "training_seed" })
    {
        Integer(config, key, 0, maxSeed);
    }

    const auto episodes = config["episodes"].get<std::uint64_t>();
    const auto steps = config["training_steps"].get<std::uint64_t>();

    for (const char* key : { "game_seed", "search_seed" })
    {
        TORCH_CHECK(config[key].get<std::uint64_t>() + episodes - 1 <= maxSeed,
                    key, " plus episode index exceeds uint32");
    }

    TORCH_CHECK(
        config["replay_seed"].get<std::uint64_t>() + steps - 1 <= maxSeed,
        "replay_seed plus batch index exceeds uint32");

    constexpr auto maxReal = std::numeric_limits<double>::max();

    Real(config, "exploration", 0.0, maxReal);
    Real(config, "temperature", 0.0, maxReal);

    TORCH_CHECK(
        Real(config, "root_noise_alpha", 0.0, RootNoiseConfig::MAX_ALPHA) > 0.0,
        "root_noise_alpha must be positive");

    Real(config, "root_noise_fraction", 0.0, 1.0);

    return config;
}

std::array<double, 3> TrainNative(const fs::path& initialWeights,
                                  const std::vector<fs::path>& batches,
                                  const fs::path& candidate)
{
    PolicyValueNetwork model;
    model->to(torch::kCPU, torch::kFloat32);
    model->LoadWeights(initialWeights);

    NativeTrainer trainer(model);
    TrainingStep last{};

    for (const auto& batch : batches)
    {
        std::ifstream input(batch, std::ios::binary);
        TORCH_CHECK(input.is_open(), "Cannot open training batch: ", batch);
        last = trainer.TrainBatch(input);
    }

    trainer.SaveCheckpoint(candidate);

    return { last.policyLoss, last.valueLoss, last.totalLoss };
}
}  // namespace

std::filesystem::path RunTrainingIteration(
    const std::filesystem::path& configPath, std::string_view trainerName,
    const IterationTrainer& trainer)
{
    using Clock = std::chrono::steady_clock;
    using Seconds = std::chrono::duration<double>;

    const auto started = Clock::now();

    TORCH_CHECK((trainerName == "cpp" && !trainer) ||
                    (trainerName == "python" && trainer),
                "Use cpp without a callback or python with a trainer callback");

    auto config = ReadConfig(configPath);

    SelfPlayEpisodeConfig episodeConfig;
    episodeConfig.trainingSuite = config.value("suite", "");
    episodeConfig.matchup = ReadMatchup(config, episodeConfig.matchupSampling);

    const auto output = Utf8Path(config["output_dir"].get<std::string>());

    auto staging = output;
    staging += ".pending";

    TORCH_CHECK(!fs::exists(fs::symlink_status(output)),
                "Iteration output already exists: ", output);
    TORCH_CHECK(!fs::exists(fs::symlink_status(staging)),
                "Iteration staging already exists: ", staging);

    const bool hasSuite = !episodeConfig.trainingSuite.empty();
    SelfPlayReplay replay(config["replay_capacity"].get<std::size_t>(),
                          hasSuite ? CheckTrainingEpisode : nullptr);
    auto provenance = Json::array();

    for (const auto& path : config["replay_episodes"])
    {
        provenance.push_back(
            AppendReplayEpisode(replay, Utf8Path(path.get<std::string>())));
    }

    const Float32Default defaultDtype;
    at::set_num_threads(1);

    torch::manual_seed(config["training_seed"].get<std::uint32_t>());

    PolicyValueNetwork initial;
    initial->to(torch::kCPU, torch::kFloat32);

    if (!config["best_model"].is_null())
    {
        initial->LoadWeights(Utf8Path(config["best_model"].get<std::string>()));
    }

    fs::create_directories(output.parent_path());
    TORCH_CHECK(fs::create_directory(staging),
                "Cannot create iteration staging: ", staging);

    try
    {
        Json manifest = { { "format_version", ITERATION_VERSION },
                          { "status", "candidate_ready" },
                          { "trainer", trainerName },
                          { "config", config },
                          { "episodes", config["replay_episodes"] },
                          { "batches", Json::array() },
                          { "initial_model", PathText(output / "initial.pt") },
                          { "candidate", PathText(output / "candidate.pt") },
                          { "episode_seeds", Json::array() },
                          { "batch_seeds", Json::array() } };
        manifest["schema_versions"] = SchemaVersions(hasSuite);

        if (hasSuite)
        {
            manifest["suite_manifest"] = SuiteManifest();
        }

        initial->SaveWeights(staging / "initial.pt");

        const auto initialChecksum = WeightChecksum(staging / "initial.pt");
        ModelEvaluator evaluator(initial);

        episodeConfig.searchLimits = { config["simulations"].get<std::size_t>(),
                                       config["max_depth"].get<std::size_t>() };
        episodeConfig.maxDecisions = config["max_decisions"].get<std::size_t>();
        episodeConfig.exploration = config["exploration"].get<double>();
        episodeConfig.rootNoise = {
            config["root_noise_alpha"].get<double>(),
            config["root_noise_fraction"].get<double>()
        };
        episodeConfig.temperature = config["temperature"].get<double>();
        episodeConfig.temperatureTurns =
            config["temperature_turns"].get<std::size_t>();

        const auto episodeCount = config["episodes"].get<std::uint32_t>();
        std::uint64_t interactions = 0;

        for (std::uint32_t i = 0; i < episodeCount; ++i)
        {
            episodeConfig.matchupIndex = i;
            episodeConfig.gameSeed =
                config["game_seed"].get<std::uint32_t>() + i;
            episodeConfig.searchSeed =
                config["search_seed"].get<std::uint32_t>() + i;

            const auto episode = RunSelfPlayEpisode(episodeConfig, evaluator);
            TORCH_CHECK(!episode.truncated, "Self-play episode was truncated");

            interactions += episode.decisions.size();

            const auto bytes = SelfPlayReplay::SerializeEpisode(episode);

            provenance.push_back(replay.AppendEpisode(bytes).ToJson());

            const auto name = EpisodeFileName(i);

            WriteBytes(staging / name, bytes);

            manifest["episodes"].push_back(PathText(output / name));
            manifest["episode_seeds"].push_back(
                { { "game_seed", episodeConfig.gameSeed },
                  { "search_seed", episodeConfig.searchSeed } });
        }

        manifest["episode_provenance"] = std::move(provenance);
        manifest["episode_provenance_checksum"] =
            EpisodeProvenanceChecksum(manifest);

        std::vector<fs::path> batches;
        const auto steps = config["training_steps"].get<std::uint32_t>();
        const auto batchSize = config["batch_size"].get<std::size_t>();

        for (std::uint32_t i = 0; i < steps; ++i)
        {
            const auto seed = config["replay_seed"].get<std::uint32_t>() + i;
            const auto bytes = replay.SampleBatch(batchSize, seed);
            const auto name = "batch-" + std::to_string(i) + ".rsbt";

            batches.push_back(staging / name);

            WriteBytes(batches.back(), bytes);

            manifest["batches"].push_back(PathText(output / name));
            manifest["batch_seeds"].push_back(seed);
        }

        manifest["replay_size"] = replay.GetSize();

        torch::manual_seed(config["training_seed"].get<std::uint32_t>());

        const auto trainingStarted = Clock::now();
        const auto losses = trainer
                                ? trainer(staging / "initial.pt", batches,
                                          staging / "candidate.pt")
                                : TrainNative(staging / "initial.pt", batches,
                                              staging / "candidate.pt");
        const Seconds trainingTime = Clock::now() - trainingStarted;

        TORCH_CHECK(WeightChecksum(staging / "initial.pt") == initialChecksum,
                    "Trainer changed initial weights");

        for (const auto loss : losses)
        {
            TORCH_CHECK(std::isfinite(loss), "Non-finite iteration loss");
        }

        manifest["losses"] = { { "step", steps },
                               { "policy", losses[0] },
                               { "value", losses[1] },
                               { "total", losses[2] } };

        PolicyValueNetwork candidate;
        candidate->to(torch::kCPU, torch::kFloat32);
        candidate->LoadWeights(staging / "candidate.pt");

        manifest["weight_checksums"] = {
            { "initial_model", initialChecksum },
            { "candidate", WeightChecksum(staging / "candidate.pt") }
        };
        manifest["compute"] = {
            { "environment_interactions", interactions },
            { "training_samples",
              static_cast<std::uint64_t>(steps) * batchSize },
            { "training_seconds", trainingTime.count() },
            { "elapsed_seconds", Seconds(Clock::now() - started).count() }
        };

        WriteJson(staging / "manifest.json", manifest);

        TORCH_CHECK(!fs::exists(fs::symlink_status(output)),
                    "Iteration output appeared before publication: ", output);

        fs::rename(staging, output);
        return output / "manifest.json";
    }
    catch (...)
    {
        std::error_code ignored;
        fs::remove_all(staging, ignored);
        throw;
    }
}
}  // namespace RosettaStone::RL

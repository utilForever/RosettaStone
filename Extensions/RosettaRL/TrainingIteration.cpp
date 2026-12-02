// Copyright (c) 2026 Chris Ohk

#include <ATen/Parallel.h>
#include <c10/core/DefaultDtype.h>
#include <c10/core/InferenceMode.h>
#include <nlohmann/json.hpp>

#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlayReplay.hpp>
#include <RosettaRL/NativeTrainer.hpp>
#include <RosettaRL/TrainingIteration.hpp>

#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>

namespace RosettaStone::RL
{
namespace
{
namespace fs = std::filesystem;
using Json = nlohmann::json;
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

std::string PathText(const fs::path& path)
{
    const auto text = path.generic_u8string();
    return { text.begin(), text.end() };
}

fs::path Utf8Path(const std::string& text)
{
    return fs::path(std::u8string(text.begin(), text.end()));
}

fs::path ReadPath(const Json& value, const fs::path& base)
{
    TORCH_CHECK(
        value.is_string() && !value.get_ref<const std::string&>().empty(),
        "Artifact paths must be nonempty strings");

    auto path = fs::weakly_canonical(
        fs::absolute(base / Utf8Path(value.get_ref<const std::string&>())));

    if (path.filename().empty() && path != path.root_path())
    {
        path = path.parent_path();
    }

    return path;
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

double Real(const Json& config, const char* key, double minimum, double maximum)
{
    const auto& value = config.at(key);
    TORCH_CHECK(value.is_number(), key, " must be a number");

    const auto number = value.get<double>();
    TORCH_CHECK(std::isfinite(number) && number >= minimum && number <= maximum,
                key, " is outside its supported range");

    return number;
}

Json ReadConfig(const fs::path& path)
{
    std::ifstream input(path);
    TORCH_CHECK(input.is_open(), "Cannot open iteration config: ", path);

    const auto provided = Json::parse(input);
    TORCH_CHECK(provided.is_object(), "Iteration config must be an object");

    Json config = { { "output_dir", nullptr },
                    { "best_model", nullptr },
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
                    { "temperature_turns", 30 } };

    for (const auto& [key, value] : provided.items())
    {
        TORCH_CHECK(config.contains(key), "Unknown iteration setting: ", key);
        config[key] = value;
    }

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

std::string ReadBytes(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    TORCH_CHECK(input.is_open(), "Cannot open replay episode: ", path);

    std::string bytes(std::istreambuf_iterator<char>(input), {});
    TORCH_CHECK(!input.bad(), "Cannot read replay episode: ", path);

    return bytes;
}

void WriteBytes(const fs::path& path, std::string_view bytes)
{
    std::ofstream output(path, std::ios::binary);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.close();
}

class ModelEvaluator final : public BatchedEvaluator
{
 public:
    explicit ModelEvaluator(PolicyValueNetwork model)
        : m_model(std::move(model))
    {
        m_model->eval();
    }

 private:
    std::vector<EvaluationResult> EvaluateBatch(
        std::span<const EvaluationInput> inputs) override
    {
        const c10::InferenceMode inference;

        std::vector<Observation> observations;
        observations.reserve(inputs.size());

        auto mask = torch::empty(
            { static_cast<std::int64_t>(inputs.size()),
              static_cast<std::int64_t>(PolicySchema::NUM_ACTIONS) },
            torch::kBool);
        auto* legal = mask.data_ptr<bool>();

        for (const auto& input : inputs)
        {
            observations.push_back(input.observation);

            for (const auto action : input.legalMask)
            {
                *legal++ = action != 0;
            }
        }

        const auto [logits, values] =
            m_model->forward(EncodeObservationBatch(observations));
        TORCH_CHECK(torch::isfinite(logits).all().item<bool>(),
                    "Self-play model produced non-finite logits");

        const auto probabilities =
            logits
                .masked_fill(mask.logical_not(),
                             -std::numeric_limits<float>::infinity())
                .softmax(1)
                .contiguous();
        const auto* priors = probabilities.data_ptr<float>();
        const auto* outcomes = values.data_ptr<float>();

        std::vector<EvaluationResult> result;
        result.reserve(inputs.size());

        for (std::size_t row = 0; row < inputs.size(); ++row)
        {
            result.push_back({ { priors, priors + PolicySchema::NUM_ACTIONS },
                               outcomes[row] });
            priors += PolicySchema::NUM_ACTIONS;
        }

        return result;
    }

    PolicyValueNetwork m_model;
};

void TrainNative(const fs::path& initialWeights,
                 const std::vector<fs::path>& batches,
                 const fs::path& candidate)
{
    PolicyValueNetwork model;
    model->to(torch::kCPU, torch::kFloat32);
    model->LoadWeights(initialWeights);

    NativeTrainer trainer(model);

    for (const auto& batch : batches)
    {
        std::ifstream input(batch, std::ios::binary);
        TORCH_CHECK(input.is_open(), "Cannot open training batch: ", batch);
        trainer.TrainBatch(input);
    }

    trainer.SaveCheckpoint(candidate);
}
}  // namespace

std::filesystem::path RunTrainingIteration(
    const std::filesystem::path& configPath, std::string_view trainerName,
    const IterationTrainer& trainer)
{
    TORCH_CHECK((trainerName == "cpp" && !trainer) ||
                    (trainerName == "python" && trainer),
                "Use cpp without a callback or python with a trainer callback");

    const auto config = ReadConfig(configPath);
    const auto output = Utf8Path(config["output_dir"].get<std::string>());
    auto staging = output;
    staging += ".pending";

    TORCH_CHECK(!fs::exists(fs::symlink_status(output)),
                "Iteration output already exists: ", output);
    TORCH_CHECK(!fs::exists(fs::symlink_status(staging)),
                "Iteration staging already exists: ", staging);

    const Float32Default defaultDtype;
    at::set_num_threads(1);

    torch::manual_seed(config["training_seed"].get<std::uint32_t>());

    PolicyValueNetwork initial;
    initial->to(torch::kCPU, torch::kFloat32);

    if (!config["best_model"].is_null())
    {
        initial->LoadWeights(Utf8Path(config["best_model"].get<std::string>()));
    }

    SelfPlayReplay replay(config["replay_capacity"].get<std::size_t>());

    for (const auto& path : config["replay_episodes"])
    {
        replay.AppendEpisode(ReadBytes(Utf8Path(path.get<std::string>())));
    }

    fs::create_directories(output.parent_path());
    TORCH_CHECK(fs::create_directory(staging),
                "Cannot create iteration staging: ", staging);

    try
    {
        Json manifest = { { "format_version", 1 },
                          { "status", "candidate_ready" },
                          { "trainer", trainerName },
                          { "config", config },
                          { "episodes", config["replay_episodes"] },
                          { "batches", Json::array() },
                          { "initial_model", PathText(output / "initial.pt") },
                          { "candidate", PathText(output / "candidate.pt") },
                          { "episode_seeds", Json::array() },
                          { "batch_seeds", Json::array() } };

        initial->SaveWeights(staging / "initial.pt");

        ModelEvaluator evaluator(initial);

        SelfPlayEpisodeConfig episodeConfig;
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

        for (std::uint32_t i = 0; i < episodeCount; ++i)
        {
            episodeConfig.gameSeed =
                config["game_seed"].get<std::uint32_t>() + i;
            episodeConfig.searchSeed =
                config["search_seed"].get<std::uint32_t>() + i;

            const auto episode = RunSelfPlayEpisode(episodeConfig, evaluator);
            TORCH_CHECK(!episode.truncated, "Self-play episode was truncated");

            const auto bytes = SelfPlayReplay::SerializeEpisode(episode);

            replay.AppendEpisode(bytes);

            const auto name = "episode-" + std::to_string(i) + ".rsep";

            WriteBytes(staging / name, bytes);

            manifest["episodes"].push_back(PathText(output / name));
            manifest["episode_seeds"].push_back(
                { { "game_seed", episodeConfig.gameSeed },
                  { "search_seed", episodeConfig.searchSeed } });
        }

        std::vector<fs::path> batches;
        const auto steps = config["training_steps"].get<std::uint32_t>();

        for (std::uint32_t i = 0; i < steps; ++i)
        {
            const auto seed = config["replay_seed"].get<std::uint32_t>() + i;
            const auto bytes = replay.SampleBatch(
                config["batch_size"].get<std::size_t>(), seed);
            const auto name = "batch-" + std::to_string(i) + ".rsbt";

            batches.push_back(staging / name);

            WriteBytes(batches.back(), bytes);

            manifest["batches"].push_back(PathText(output / name));
            manifest["batch_seeds"].push_back(seed);
        }

        manifest["replay_size"] = replay.GetSize();

        torch::manual_seed(config["training_seed"].get<std::uint32_t>());

        if (trainer)
        {
            trainer(staging / "initial.pt", batches, staging / "candidate.pt");
        }
        else
        {
            TrainNative(staging / "initial.pt", batches,
                        staging / "candidate.pt");
        }

        PolicyValueNetwork candidate;
        candidate->to(torch::kCPU, torch::kFloat32);
        candidate->LoadWeights(staging / "candidate.pt");

        WriteBytes(staging / "manifest.json", manifest.dump(2) + "\n");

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

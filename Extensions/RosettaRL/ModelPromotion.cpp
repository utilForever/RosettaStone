// Copyright (c) 2026 Chris Ohk

#include <RosettaRL/ArenaEvaluation.hpp>
#include <RosettaRL/ModelPromotion.hpp>
#include <RosettaRL/PolicyValueNetwork.hpp>

#include <Rosetta/PlayMode/Agents/SelfPlayReplay.hpp>

#include <torch/version.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>

namespace RosettaStone::RL
{
namespace
{
namespace fs = std::filesystem;
using Json = nlohmann::json;

std::string PathText(const fs::path& path)
{
    const auto text = path.generic_u8string();
    return { text.begin(), text.end() };
}

fs::path ReadPath(const Json& value, const fs::path& base)
{
    TORCH_CHECK(
        value.is_string() && !value.get_ref<const std::string&>().empty(),
        "Artifact paths must be nonempty strings");

    const auto& text = value.get_ref<const std::string&>();
    auto path = fs::weakly_canonical(
        fs::absolute(base / fs::path(std::u8string(text.begin(), text.end()))));

    if (path.filename().empty() && path != path.root_path())
    {
        path = path.parent_path();
    }

    return path;
}

Json ReadJson(const fs::path& path)
{
    std::ifstream input(path);
    TORCH_CHECK(input.is_open(), "Cannot open promotion input: ", path);

    auto result = Json::parse(input);
    TORCH_CHECK(result.is_object(), "Promotion inputs must be JSON objects");

    return result;
}

void WriteJson(const fs::path& path, const Json& value)
{
    std::ofstream output;
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output.open(path, std::ios::binary);
    output << value.dump(2) << '\n';
    output.close();
}

bool Exists(const fs::path& path)
{
    return fs::exists(fs::symlink_status(path));
}

bool IsWithin(const fs::path& path, const fs::path& parent)
{
    return std::mismatch(parent.begin(), parent.end(), path.begin(), path.end())
               .first == parent.end();
}

void CheckOutputAliases(fs::path path, const fs::path& lock)
{
    // The existing lock also identifies aliases of an absent best-model path.
    while (path.has_filename())
    {
        std::error_code ignored;
        TORCH_CHECK(!fs::equivalent(path, lock, ignored),
                    "Promotion output aliases the best-model lock");

        auto siblingLock = path;
        siblingLock += ".promotion-lock";
        TORCH_CHECK(!fs::equivalent(siblingLock, lock, ignored),
                    "Promotion output aliases the best-model path");

        path = path.parent_path();
    }
}

Json CheckManifest(const Json& manifest)
{
    using namespace PlayMode;

    const Json versions = { { "artifact",
                              PolicyValueNetworkImpl::ARTIFACT_VERSION },
                            { "model", PolicyValueNetworkImpl::MODEL_VERSION },
                            { "observation", ObservationSchema::VERSION },
                            { "policy", PolicySchema::VERSION },
                            { "sample", SelfPlaySample::VERSION },
                            { "replay", SelfPlayReplay::VERSION } };
    TORCH_CHECK(manifest.at("format_version").is_number_integer() &&
                    manifest.at("format_version") == 1 &&
                    manifest.at("status") == "candidate_ready",
                "Unsupported candidate manifest");

    const auto& provided = manifest.at("schema_versions");
    TORCH_CHECK(provided.is_object() && provided.size() == versions.size(),
                "Incompatible manifest schema versions");

    for (const auto& [key, version] : versions.items())
    {
        TORCH_CHECK(
            provided.at(key).is_number_integer() && provided.at(key) == version,
            "Incompatible manifest schema version: ", key);
    }

    TORCH_CHECK(
        manifest.at("trainer") == "cpp" || manifest.at("trainer") == "python",
        "Unsupported trainer frontend");

    const auto& config = manifest.at("config");
    TORCH_CHECK(config.is_object(), "Missing training configuration");

    for (const char* key :
         { "game_seed", "search_seed", "replay_seed", "training_seed" })
    {
        TORCH_CHECK(config.at(key).is_number_unsigned() ||
                        (config.at(key).is_number_integer() &&
                         config.at(key).get<std::int64_t>() >= 0),
                    "Missing training seed: ", key);
    }
    const auto& losses = manifest.at("losses");
    TORCH_CHECK(losses.at("step").is_number_integer() &&
                    losses.at("step").get<double>() > 0 &&
                    losses.at("step") == config.at("training_steps"),
                "Loss step must match training_steps");

    for (const char* key : { "policy", "value", "total" })
    {
        TORCH_CHECK(losses.at(key).is_number() &&
                        std::isfinite(losses.at(key).get<double>()),
                    "Training losses must be finite");
    }

    return versions;
}

struct PromotionLock
{
    fs::path path;

    explicit PromotionLock(fs::path target) : path(std::move(target))
    {
        TORCH_CHECK(fs::create_directory(path),
                    "Promotion lock already exists: ", path);
    }

    ~PromotionLock()
    {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};
}  // namespace

std::string RunModelPromotion(const std::filesystem::path& configPath)
{
    auto config = ReadJson(configPath);

    for (const auto& [key, value] : config.items())
    {
        TORCH_CHECK(key == "candidate_manifest" || key == "best_model" ||
                        key == "output_dir" || key == "threshold" ||
                        key == "arena",
                    "Unknown promotion setting: ", key);
    }

    if (!config.contains("threshold"))
    {
        config["threshold"] = 0.55;
    }

    TORCH_CHECK(config["threshold"].is_number(), "threshold must be a number");

    const auto threshold = config["threshold"].get<double>();
    TORCH_CHECK(std::isfinite(threshold) && threshold > 0.5 && threshold <= 1.0,
                "threshold must be in (0.5, 1]");

    const auto base = fs::absolute(configPath).parent_path();
    const auto manifestPath = ReadPath(config.at("candidate_manifest"), base);
    const auto manifest = ReadJson(manifestPath);
    const auto versions = CheckManifest(manifest);
    const auto candidate =
        ReadPath(manifest.at("candidate"), manifestPath.parent_path());
    const auto best = ReadPath(config.at("best_model"), base);
    const auto output = ReadPath(config.at("output_dir"), base);

    auto staging = output;
    staging += ".pending";

    auto lockPath = best;
    lockPath += ".promotion-lock";

    TORCH_CHECK(!Exists(output) && !Exists(staging),
                "Promotion output or staging already exists");
    TORCH_CHECK(!IsWithin(output, best) && !IsWithin(best, output) &&
                    !IsWithin(staging, best) && !IsWithin(best, staging),
                "Promotion output overlaps the best-model path");
    TORCH_CHECK(!IsWithin(output, lockPath) && !IsWithin(lockPath, output) &&
                    !IsWithin(staging, lockPath) &&
                    !IsWithin(lockPath, staging),
                "Promotion output overlaps the best-model lock");
    TORCH_CHECK(fs::is_regular_file(candidate),
                "Candidate must be a weight file");
    TORCH_CHECK(!Exists(best) || fs::is_regular_file(best),
                "Best model must be a weight file");
    TORCH_CHECK(best != candidate && best != manifestPath &&
                    best != fs::weakly_canonical(configPath),
                "Best model must not overwrite promotion inputs");

    auto arenaConfig = config.at("arena");
    TORCH_CHECK(arenaConfig.is_object() && !arenaConfig.contains("candidate") &&
                    !arenaConfig.contains("incumbent"),
                "Promotion owns the arena candidate and incumbent paths");

    fs::create_directories(best.parent_path());

    const PromotionLock lock(lockPath);
    CheckOutputAliases(output, lockPath);
    CheckOutputAliases(staging, lockPath);
    TORCH_CHECK(!Exists(output) && !Exists(staging),
                "Promotion output or staging appeared while locking");

    fs::create_directories(output.parent_path());

    TORCH_CHECK(fs::create_directory(staging),
                "Cannot create promotion staging");

    try
    {
        fs::copy_file(candidate, staging / "candidate.pt");

        const bool hasIncumbent = Exists(best);

        if (hasIncumbent)
        {
            fs::copy_file(best, staging / "incumbent.pt");
        }

        arenaConfig["candidate"] = PathText(staging / "candidate.pt");
        arenaConfig["incumbent"] =
            hasIncumbent ? Json(PathText(staging / "incumbent.pt"))
                         : Json(nullptr);

        WriteJson(staging / "arena.json", arenaConfig);

        auto arena = Json::parse(RunArenaEvaluation(staging / "arena.json"));
        const bool accepted = arena.at("score").get<double>() >= threshold;

        arena["config"]["candidate"] = PathText(output / "candidate.pt");

        if (hasIncumbent)
        {
            arena["config"]["incumbent"] = PathText(output / "incumbent.pt");
        }

        const Json decision = {
            { "format_version", 1 },
            { "decision", accepted ? "accepted" : "rejected" },
            { "threshold", threshold },
            { "best_model", PathText(best) },
            { "candidate",
              { { "id", PathText(output / "candidate.pt") },
                { "source", PathText(candidate) } } },
            { "incumbent",
              { { "id", hasIncumbent ? PathText(output / "incumbent.pt")
                                     : "uniform_policy_v1" },
                { "source",
                  hasIncumbent ? Json(PathText(best)) : Json(nullptr) } } },
            { "schema_versions", versions },
            { "training", manifest },
            { "runtime",
              { { "torch_version", TORCH_VERSION },
                { "engine_revision", ROSETTA_RL_REVISION },
                { "engine_dirty", ROSETTA_RL_DIRTY },
                { "cards_sha256", ROSETTA_RL_CARDS_SHA256 },
                { "collectible_cards_sha256", ROSETTA_RL_COLLECTIBLE_SHA256 },
                { "compiler", ROSETTA_RL_COMPILER },
                { "platform", ROSETTA_RL_PLATFORM },
                { "execution", "cpu_float32_single_thread" } } },
            { "arena", arena }
        };

        WriteJson(staging / "arena.json", arena["config"]);
        WriteJson(staging / "decision.json", decision);

        TORCH_CHECK(!Exists(output),
                    "Promotion output appeared before publication");

        fs::rename(staging, output);

        if (accepted)
        {
            const auto temporary = lock.path / "best.pt";
            fs::copy_file(output / "candidate.pt", temporary);

            if (hasIncumbent)
            {
                fs::permissions(temporary, fs::status(best).permissions());
            }

            fs::rename(temporary, best);
        }

        return decision.dump(2) + "\n";
    }
    catch (...)
    {
        std::error_code ignored;
        fs::remove_all(staging, ignored);
        throw;
    }
}
}  // namespace RosettaStone::RL

// Copyright (c) 2026 Chris Ohk

#include <RosettaRL/ArenaEvaluation.hpp>
#include <RosettaRL/ArtifactUtils.hpp>
#include <RosettaRL/ModelPromotion.hpp>
#include <RosettaRL/Suites.hpp>

#include <Rosetta/PlayMode/Agents/SelfPlayReplay.hpp>

#include <c10/util/Exception.h>
#include <torch/version.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <limits>

namespace RosettaStone::RL
{
namespace
{
namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace Utils;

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

std::optional<std::uint64_t> CheckEpisodeProvenance(const Json& manifest,
                                                    const fs::path& base)
{
    auto config = manifest.at("config");
    const auto& episodes = manifest.at("episodes");
    TORCH_CHECK(manifest.contains("episode_provenance"),
                "Missing episode provenance");

    const auto& provenance = manifest.at("episode_provenance");
    const auto& seeds = manifest.at("episode_seeds");
    const auto& replay = config.at("replay_episodes");
    constexpr auto maxSeed = std::numeric_limits<std::uint32_t>::max();
    const auto count = Integer(config, "episodes", 1, maxSeed);
    TORCH_CHECK(episodes.is_array() && provenance.is_array() &&
                    replay.is_array() && seeds.is_array() &&
                    seeds.size() == count &&
                    episodes.size() == replay.size() + count &&
                    provenance.size() == episodes.size(),
                "Missing episode provenance or seeds");

    const auto output = ReadPath(config.at("output_dir"), base);
    const bool hasChecksum = manifest.contains("episode_provenance_checksum");

    if (hasChecksum)
    {
        const auto& checksum = manifest.at("episode_provenance_checksum");
        TORCH_CHECK(checksum.is_number_unsigned() &&
                        checksum.get<std::uint64_t>() ==
                            EpisodeProvenanceChecksum(manifest),
                    "Invalid episode provenance checksum");
    }

    const auto check =
        config.contains("suite") ? CheckTrainingEpisode : nullptr;
    // RSEP stores a uint32 row count, even with a larger decision limit.
    constexpr auto maxRows = std::numeric_limits<std::uint32_t>::max();
    constexpr auto maxSize = std::numeric_limits<std::size_t>::max();
    const bool hasCompute = manifest.contains("compute");
    const auto limit =
        hasCompute ? std::min<std::uint64_t>(
                         maxRows, Integer(config, "max_decisions", 1, maxSize))
                   : maxRows;
    const auto capacity =
        hasCompute ? Integer(config, "replay_capacity", 1, maxSize) : 1;
    const auto retained = [capacity](std::uint64_t size, std::uint64_t rows) {
        return size + std::min(capacity - size, rows);
    };

    std::uint64_t minImported = 0;
    std::uint64_t maxImported = 0;
    std::uint64_t verified = 0;
    std::uint64_t missing = 0;

    for (std::size_t i = 0; i < episodes.size(); ++i)
    {
        const auto path = ReadPath(episodes[i], base);

        if (i < replay.size())
        {
            TORCH_CHECK(replay[i] == episodes[i],
                        "Inconsistent replay episode path");
        }
        else
        {
            const auto index = static_cast<std::uint32_t>(i - replay.size());
            TORCH_CHECK(path == output / EpisodeFileName(index),
                        "Inconsistent generated episode path");
        }

        if (Exists(path))
        {
            PlayMode::SelfPlayReplay verifier(
                i < replay.size() ? capacity : maxRows, check);
            TORCH_CHECK(
                AppendReplayEpisode(verifier, path).dump() ==
                    provenance[i].dump(),
                "Inconsistent replay episode provenance: ", PathText(path));

            if (i < replay.size())
            {
                minImported = retained(minImported, verifier.GetSize());
                maxImported = retained(maxImported, verifier.GetSize());
            }
            else
            {
                TORCH_CHECK(verifier.GetSize() <= limit,
                            "Episode interactions exceed max_decisions");
                verified += verifier.GetSize();
            }
        }
        else if (i < replay.size())
        {
            // Imported games cannot be reconstructed from this run's seeds.
            TORCH_CHECK(hasChecksum, "Cannot verify missing replay episode: ",
                        PathText(path));
            const auto record =
                PlayMode::EpisodeProvenance::FromJson(provenance[i]);

            if (check)
            {
                check(record);
            }

            minImported = retained(minImported, 1);
            maxImported = retained(maxImported, maxRows);
        }
        else
        {
            ++missing;
        }
    }

    PlayMode::SelfPlayEpisodeConfig episode;
    episode.trainingSuite = config.value("suite", "");
    episode.matchup = ReadMatchup(config, episode.matchupSampling);

    const auto gameSeed = Integer(config, "game_seed", 0, maxSeed - count + 1);
    const auto searchSeed =
        Integer(config, "search_seed", 0, maxSeed - count + 1);

    for (std::uint32_t i = 0; i < count; ++i)
    {
        const auto index = replay.size() + i;

        episode.matchupIndex = i;
        episode.gameSeed = static_cast<std::uint32_t>(gameSeed + i);
        episode.searchSeed = static_cast<std::uint32_t>(searchSeed + i);

        const Json seed = { { "game_seed", episode.gameSeed },
                            { "search_seed", episode.searchSeed } };
        TORCH_CHECK(seeds[i].dump() == seed.dump() &&
                        provenance[index].dump() ==
                            episode.ResolveProvenance().ToJson().dump(),
                    "Incompatible episode provenance or seeds");
    }

    if (hasCompute)
    {
        const auto interactions =
            Integer(manifest.at("compute"), "environment_interactions",
                    verified + missing, verified + missing * limit);
        // Imports occupy replay slots but do not count as new interactions.
        const auto size = Integer(manifest, "replay_size", 1, capacity);
        TORCH_CHECK(size >= retained(minImported, interactions) &&
                        size <= retained(maxImported, interactions),
                    "Inconsistent environment_interactions and replay_size");
    }

    return missing ? std::nullopt : std::optional{ verified };
}
}  // namespace

std::optional<std::uint64_t> Utils::CheckCandidateManifest(const Json& manifest,
                                                           const fs::path& base)
{
    const auto versions = SchemaVersions(manifest.contains("suite_manifest"));
    TORCH_CHECK(manifest.at("format_version").is_number_integer() &&
                    manifest.at("format_version") == ITERATION_VERSION &&
                    manifest.at("status") == "candidate_ready",
                "Unsupported candidate manifest");

    const auto& provided = manifest.at("schema_versions");
    TORCH_CHECK(provided.is_object() && provided.size() == versions.size(),
                "Incompatible manifest schema versions");

    for (const auto& [key, version] : versions.items())
    {
        TORCH_CHECK(provided.contains(key) &&
                        provided.at(key).is_number_integer() &&
                        provided.at(key) == version,
                    "Incompatible manifest schema version: ", key);
    }

    TORCH_CHECK(
        manifest.at("trainer") == "cpp" || manifest.at("trainer") == "python",
        "Unsupported trainer frontend");

    const auto& config = manifest.at("config");
    TORCH_CHECK(config.is_object(), "Missing training configuration");

    const auto interactions = CheckEpisodeProvenance(manifest, base);

    if (manifest.contains("compute"))
    {
        const auto& cost = manifest.at("compute");
        const auto samples = CheckTrainingBudget(config);
        Integer(cost, "training_samples", samples, samples);

        const auto elapsed = Real(cost, "elapsed_seconds", 0.0,
                                  std::numeric_limits<double>::max());
        Real(cost, "training_seconds", 0.0, elapsed);
    }

    for (const char* key : { "replay_seed", "training_seed" })
    {
        Integer(config, key, 0, std::numeric_limits<std::uint32_t>::max());
    }

    const auto& losses = manifest.at("losses");
    TORCH_CHECK(losses.at("step").is_number_integer() &&
                    losses.at("step").get<double>() > 0 &&
                    losses.at("step") == config.at("training_steps"),
                "Loss step must match training_steps");

    for (const char* key : { "policy", "value", "total" })
    {
        constexpr auto maxReal = std::numeric_limits<double>::max();
        Real(losses, key, -maxReal, maxReal);
    }

    return interactions;
}

namespace
{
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
    const auto config = ReadConfig(configPath,
                                   { { "candidate_manifest", nullptr },
                                     { "best_model", nullptr },
                                     { "output_dir", nullptr },
                                     { "threshold", 0.55 },
                                     { "arena", nullptr } },
                                   "promotion");

    const auto threshold = Real(config, "threshold", 0.5, 1.0);
    TORCH_CHECK(threshold > 0.5, "threshold must be in (0.5, 1]");

    const auto base = fs::absolute(configPath).parent_path();
    const auto manifestPath = ReadPath(config.at("candidate_manifest"), base);

    const auto manifest = ReadJson(manifestPath, "candidate manifest");
    CheckCandidateManifest(manifest, manifestPath.parent_path());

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

    CheckSelectionSuite(manifest, arenaConfig);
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
        CheckWeightChecksum(manifest, "candidate", staging / "candidate.pt");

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
            { "schema_versions", manifest.at("schema_versions") },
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

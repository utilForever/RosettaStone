// Copyright (c) 2026 Chris Ohk

#include <RosettaRL/ArtifactUtils.hpp>

#include <Rosetta/Common/Fnv1a64.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlayReplay.hpp>
#include <Rosetta/PlayMode/Decks/DeckManifest.hpp>
#include <RosettaRL/PolicyValueNetwork.hpp>
#include <RosettaRL/Suites.hpp>

#include <nlohmann/json.hpp>

#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>

namespace RosettaStone::RL::Utils
{
namespace fs = std::filesystem;
using Json = nlohmann::json;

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

namespace
{
std::string ReadBytes(const fs::path& path)
{
    TORCH_CHECK(fs::is_regular_file(path),
                "Expected an artifact file: ", PathText(path));

    std::ifstream input(path, std::ios::binary);
    TORCH_CHECK(input.is_open(), "Cannot open artifact: ", PathText(path));

    std::string bytes(std::istreambuf_iterator<char>(input), {});
    TORCH_CHECK(!input.bad(), "Cannot read artifact: ", PathText(path));

    return bytes;
}
}  // namespace

Json AppendReplayEpisode(PlayMode::SelfPlayReplay& replay, const fs::path& path)
{
    return replay.AppendEpisode(ReadBytes(path)).ToJson();
}

std::uint64_t WeightChecksum(const fs::path& path)
{
    return Fnv1a64(ReadBytes(path));
}

void CheckWeightChecksum(const Json& manifest, const char* key,
                         const fs::path& path)
{
    if (!manifest.contains("weight_checksums"))
    {
        return;
    }

    const auto& sums = manifest.at("weight_checksums");
    TORCH_CHECK(sums.contains(key) && sums.at(key).is_number_unsigned() &&
                    sums.at(key).get<std::uint64_t>() == WeightChecksum(path),
                "Invalid ", key, " weight checksum: ", PathText(path));
}

std::uint64_t CheckTrainingBudget(const Json& config)
{
    constexpr auto maxSize = std::numeric_limits<std::size_t>::max();
    Integer(config, "simulations", 2, maxSize);
    Integer(config, "max_depth", 1, maxSize);
    Real(config, "exploration", 0.0, std::numeric_limits<double>::max());

    constexpr auto maxCount = std::numeric_limits<std::uint32_t>::max();
    return Integer(config, "training_steps", 1, maxCount) *
           Integer(config, "batch_size", 1, maxCount);
}

std::uint64_t EpisodeProvenanceChecksum(const Json& manifest)
{
    return Fnv1a64(Json::array({ manifest.at("episodes"),
                                 manifest.at("episode_provenance") })
                       .dump());
}

Json ReadJson(const fs::path& path, std::string_view description)
{
    std::ifstream input(path);
    TORCH_CHECK(input.is_open(), "Cannot open ", description, ": ", path);

    auto result = Json::parse(input);
    TORCH_CHECK(result.is_object(), description, " must be a JSON object");

    return result;
}

Json ReadConfig(const fs::path& path, Json defaults, std::string_view kind)
{
    auto provided = ReadJson(path, std::string(kind) + " config");

    if (provided.contains("suite"))
    {
        ApplySuite(provided, kind);
        defaults["suite"] = provided.at("suite");
    }

    for (const auto& [key, value] : provided.items())
    {
        TORCH_CHECK(defaults.contains(key), "Unknown ", kind,
                    " setting: ", key);
        defaults[key] = value;
    }

    return defaults;
}

PlayMode::DeckMatchup ReadMatchup(
    Json& config, std::optional<PlayMode::MatchupSampling>& sampling)
{
    const auto& matchup = config["matchup"];
    auto& settings = config["matchup_sampling"];

    if (!settings.is_null())
    {
        TORCH_CHECK(matchup.is_null() && settings.is_object(),
                    "matchup_sampling must be an object and excludes matchup");

        if (!settings.contains("deck_ids"))
        {
            settings["deck_ids"] = Json::array();

            for (const auto& manifest : PlayMode::GetSupportedDeckManifests())
            {
                settings["deck_ids"].push_back(manifest.id);
            }
        }

        if (!settings.contains("allow_mirrors"))
        {
            settings["allow_mirrors"] = true;
        }

        sampling = PlayMode::MatchupSampling::FromJson(settings);
        config.erase("matchup");

        return {};
    }

    sampling.reset();
    config.erase("matchup_sampling");

    if (matchup.is_null())
    {
        config.erase("matchup");
        return {};
    }

    TORCH_CHECK(
        matchup.is_object() && matchup.size() == 2 &&
            matchup.contains("player1") && matchup.contains("player2") &&
            matchup["player1"].is_string() && matchup["player2"].is_string(),
        "matchup requires player1 and player2 deck IDs");

    const auto& first = matchup["player1"].get_ref<const std::string&>();
    const auto& second = matchup["player2"].get_ref<const std::string&>();

    return { PlayMode::GetSupportedDeckManifest(first).id,
             PlayMode::GetSupportedDeckManifest(second).id };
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

void WriteBytes(const fs::path& path, std::string_view bytes)
{
    std::ofstream output;

    output.exceptions(std::ios::failbit | std::ios::badbit);
    output.open(path, std::ios::binary);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.close();
}

void WriteJson(const fs::path& path, const Json& value)
{
    WriteBytes(path, value.dump(2) + "\n");
}

Json SchemaVersions(bool hasSuite)
{
    using namespace PlayMode;

    Json versions = { { "artifact", PolicyValueNetworkImpl::ARTIFACT_VERSION },
                      { "model", PolicyValueNetworkImpl::MODEL_VERSION },
                      { "observation", ObservationSchema::VERSION },
                      { "policy", PolicySchema::VERSION },
                      { "sample", SelfPlaySample::VERSION },
                      { "replay", SelfPlayReplay::VERSION },
                      { "episode", SelfPlayReplay::EPISODE_VERSION },
                      { "provenance", EpisodeProvenance::VERSION } };

    if (hasSuite)
    {
        versions["episode"] = SelfPlayReplay::SUITE_EPISODE_VERSION;
        versions["provenance"] = EpisodeProvenance::SUITE_VERSION;
        versions["suite"] = SuiteManifest().at("format_version");
    }

    return versions;
}
}  // namespace RosettaStone::RL::Utils

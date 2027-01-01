// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_RL_ARTIFACT_UTILS_HPP
#define ROSETTASTONE_RL_ARTIFACT_UTILS_HPP

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace RosettaStone::PlayMode
{
struct DeckMatchup;
struct MatchupSampling;
class SelfPlayReplay;
}  // namespace RosettaStone::PlayMode

namespace RosettaStone::RL::Utils
{
inline constexpr std::uint32_t ITERATION_VERSION = 2;

inline std::string EpisodeFileName(std::uint32_t index)
{
    return "episode-" + std::to_string(index) + ".rsep";
}

std::string PathText(const std::filesystem::path& path);
std::filesystem::path Utf8Path(const std::string& text);
std::filesystem::path ReadPath(const nlohmann::json& value,
                               const std::filesystem::path& base);

nlohmann::json AppendReplayEpisode(PlayMode::SelfPlayReplay& replay,
                                   const std::filesystem::path& path);
std::uint64_t EpisodeProvenanceChecksum(const nlohmann::json& manifest);
std::uint64_t WeightChecksum(const std::filesystem::path& path);
void CheckWeightChecksum(const nlohmann::json& manifest, const char* key,
                         const std::filesystem::path& path);

//! Validate the training and search settings and return the sampled row count.
std::uint64_t CheckTrainingBudget(const nlohmann::json& config);

//! Check the recorded cost even for partial archives. Return the exact number
//! of new decisions only when every generated episode is available.
std::optional<std::uint64_t> CheckCandidateManifest(
    const nlohmann::json& manifest, const std::filesystem::path& base);

nlohmann::json ReadJson(const std::filesystem::path& path,
                        std::string_view description);
nlohmann::json ReadConfig(const std::filesystem::path& path,
                          nlohmann::json defaults, std::string_view kind);
//! Resolve the fixed decks or the full sampling pool before Torch setup.
PlayMode::DeckMatchup ReadMatchup(
    nlohmann::json& config, std::optional<PlayMode::MatchupSampling>& sampling);
std::uint64_t Integer(const nlohmann::json& config, const char* key,
                      std::uint64_t minimum, std::uint64_t maximum);
double Real(const nlohmann::json& config, const char* key, double minimum,
            double maximum);

void WriteBytes(const std::filesystem::path& path, std::string_view bytes);
void WriteJson(const std::filesystem::path& path, const nlohmann::json& value);
nlohmann::json SchemaVersions(bool hasSuite = false);
}  // namespace RosettaStone::RL::Utils

#endif  // ROSETTASTONE_RL_ARTIFACT_UTILS_HPP

// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_RL_SUITES_HPP
#define ROSETTASTONE_RL_SUITES_HPP

#include <nlohmann/json_fwd.hpp>

#include <string_view>

namespace RosettaStone::PlayMode
{
struct DeckManifest;
struct EpisodeProvenance;
}  // namespace RosettaStone::PlayMode

namespace RosettaStone::RL
{
const nlohmann::json& SuiteManifest();
void CheckSuiteDecks(const nlohmann::json& decks,
                     const PlayMode::DeckManifest& first,
                     const PlayMode::DeckManifest& second);
void CheckSuiteManifest(const nlohmann::json& manifest);
void ApplySuite(nlohmann::json& config, std::string_view kind);
void CheckTrainingEpisode(const PlayMode::EpisodeProvenance& episode);
void CheckSelectionSuite(const nlohmann::json& manifest,
                         const nlohmann::json& arena);
}  // namespace RosettaStone::RL

#endif  // ROSETTASTONE_RL_SUITES_HPP

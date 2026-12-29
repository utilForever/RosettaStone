// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_RL_SUITES_HPP
#define ROSETTASTONE_RL_SUITES_HPP

#include <nlohmann/json_fwd.hpp>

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
void CheckTrainingEpisode(const PlayMode::EpisodeProvenance& episode);
}  // namespace RosettaStone::RL

#endif  // ROSETTASTONE_RL_SUITES_HPP

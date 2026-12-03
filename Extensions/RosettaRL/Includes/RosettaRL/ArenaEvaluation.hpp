// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_RL_ARENA_EVALUATION_HPP
#define ROSETTASTONE_RL_ARENA_EVALUATION_HPP

#include <filesystem>
#include <string>

namespace RosettaStone::RL
{
//! Runs paired-seat CPU evaluation from a JSON config and returns a JSON
//! report. Each model is a shared weights path, relative to the config file, or
//! null for uniform-policy MCTS. Both agents share search limits and
//! information access, with no root noise or action sampling. Cutoffs and
//! invalid inputs throw without returning a partial report. Does not write or
//! promote models.
std::string RunArenaEvaluation(const std::filesystem::path& configPath);
}  // namespace RosettaStone::RL

#endif  // ROSETTASTONE_RL_ARENA_EVALUATION_HPP

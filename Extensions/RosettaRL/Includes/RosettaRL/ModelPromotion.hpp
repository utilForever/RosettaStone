// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_RL_MODEL_PROMOTION_HPP
#define ROSETTASTONE_RL_MODEL_PROMOTION_HPP

#include <filesystem>
#include <string>

namespace RosettaStone::RL
{
//! Evaluates archived candidate/incumbent snapshots and atomically replaces
//! best_model when score >= threshold (default 0.55). Returns the archived JSON
//! decision. An accepted decision records evaluation, not proof of replacement:
//! interruption after archiving may leave the old best. Requires unused output
//! and .pending paths; an abandoned best_model.promotion-lock blocks retry.
//! A missing best_model uses uniform-policy MCTS as the initial incumbent.
std::string RunModelPromotion(const std::filesystem::path& configPath);
}  // namespace RosettaStone::RL

#endif  // ROSETTASTONE_RL_MODEL_PROMOTION_HPP

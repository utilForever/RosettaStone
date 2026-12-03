// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_RL_TRAINING_ITERATION_HPP
#define ROSETTASTONE_RL_TRAINING_ITERATION_HPP

#include <array>
#include <filesystem>
#include <functional>
#include <string_view>
#include <vector>

namespace RosettaStone::RL
{
using IterationTrainer =
    std::function<std::array<double, 3>(
        const std::filesystem::path& initialWeights,
        const std::vector<std::filesystem::path>& batches,
        const std::filesystem::path& candidate)>;

//! Runs one CPU iteration from a JSON config, publishing a candidate-ready
//! manifest only after self-play, replay sampling, training and weight loading
//! succeed. Relative paths use the config file's directory. The output and its
//! .pending sibling must be absent. Failure removes this run's staging files;
//! existing replay episodes and the current best model are never modified.
//! Use "cpp" without a callback or "python" with a trainer callback. The
//! callback must train from initialWeights, write the shared weight format,
//! and return the final batch's pre-update policy, value and total losses.
//! Returns the published manifest path. Does not evaluate or promote candidates.
std::filesystem::path RunTrainingIteration(
    const std::filesystem::path& configPath, std::string_view trainerName,
    const IterationTrainer& trainer = {});
}  // namespace RosettaStone::RL

#endif  // ROSETTASTONE_RL_TRAINING_ITERATION_HPP

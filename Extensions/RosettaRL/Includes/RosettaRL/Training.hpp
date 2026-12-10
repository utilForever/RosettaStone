// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_RL_TRAINING_HPP
#define ROSETTASTONE_RL_TRAINING_HPP

#include <RosettaRL/PolicyValueNetwork.hpp>

#include <array>
#include <filesystem>
#include <iosfwd>
#include <utility>
#include <vector>

namespace RosettaStone::RL
{
//! Fixed MVP SGD learning rate used by both training frontends.
inline constexpr double TRAINING_LEARNING_RATE = 0.01;

//! Policy, value and regularized total losses on the forward pass's graph.
std::array<torch::Tensor, 3> ComputeTrainingLosses(
    const PolicyValueNetworkImpl& model,
    const std::pair<torch::Tensor, torch::Tensor>& predictions,
    const torch::Tensor& policyTargets, const torch::Tensor& outcomes);

//! Reads one self-play sample, replay batch or native tensor archive on CPU.
//! Returns observations, policy targets and outcomes in that order.
std::vector<torch::Tensor> ReadTrainingBatch(std::istream& input);

//! Atomically replaces the shared weights at the checkpoint's target.
void SaveTrainingCheckpoint(const PolicyValueNetworkImpl& model,
                            const std::filesystem::path& weights);
}  // namespace RosettaStone::RL

#endif  // ROSETTASTONE_RL_TRAINING_HPP

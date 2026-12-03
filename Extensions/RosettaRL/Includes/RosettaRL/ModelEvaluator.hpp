// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_RL_MODEL_EVALUATOR_HPP
#define ROSETTASTONE_RL_MODEL_EVALUATOR_HPP

#include <Rosetta/PlayMode/Agents/BatchedEvaluator.hpp>
#include <RosettaRL/PolicyValueNetwork.hpp>

namespace RosettaStone::RL
{
//! CPU float32 inference shared by self-play and arena search.
//! The model must already be on CPU with float32 parameters.
//! CPU autocast is disabled for evaluation and the caller's state is restored.
class ModelEvaluator final : public PlayMode::BatchedEvaluator
{
 public:
    explicit ModelEvaluator(PolicyValueNetwork model);

 private:
    std::vector<PlayMode::EvaluationResult> EvaluateBatch(
        std::span<const PlayMode::EvaluationInput> inputs) override;

    PolicyValueNetwork m_model;
};
}  // namespace RosettaStone::RL

#endif  // ROSETTASTONE_RL_MODEL_EVALUATOR_HPP

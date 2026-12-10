// Copyright (c) 2026 Chris Ohk

#include <RosettaRL/NativeTrainer.hpp>

#include <utility>

namespace RosettaStone::RL
{
NativeTrainer::NativeTrainer(PolicyValueNetwork model)
    : m_model(std::move(model)),
      m_optimizer(m_model->parameters(), TRAINING_LEARNING_RATE)
{
    // Do nothing
}

TrainingStep NativeTrainer::TrainBatch(const torch::Tensor& observations,
                                       const torch::Tensor& policyTargets,
                                       const torch::Tensor& outcomes)
{
    m_model->train();

    const auto [policyLoss, valueLoss, totalLoss] = ComputeTrainingLosses(
        *m_model, m_model->forward(observations), policyTargets, outcomes);
    const TrainingStep result{ m_steps + 1, policyLoss.item<double>(),
                               valueLoss.item<double>(),
                               totalLoss.item<double>() };

    m_optimizer.zero_grad();
    totalLoss.backward();
    m_optimizer.step();

    m_steps = result.step;
    return result;
}

TrainingStep NativeTrainer::TrainBatch(std::istream& input)
{
    const auto batch = ReadTrainingBatch(input);
    return TrainBatch(batch[0], batch[1], batch[2]);
}

void NativeTrainer::SaveCheckpoint(const std::filesystem::path& weights) const
{
    SaveTrainingCheckpoint(*m_model, weights);
}
}  // namespace RosettaStone::RL

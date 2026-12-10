// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_RL_NATIVE_TRAINER_HPP
#define ROSETTASTONE_RL_NATIVE_TRAINER_HPP

#include <torch/optim/sgd.h>

#include <RosettaRL/Training.hpp>

#include <cstddef>
#include <filesystem>
#include <iosfwd>

namespace RosettaStone::RL
{
struct TrainingStep
{
    std::size_t step;
    double policyLoss;
    double valueLoss;
    double totalLoss;
};

//! Plain SGD on the shared model. The model handle retains the trained weights.
class NativeTrainer
{
 public:
    explicit NativeTrainer(PolicyValueNetwork model);

    //! Trains on one nonempty batch of raw observations, normalized visit
    //! probabilities [B, NUM_ACTIONS] and player-relative outcomes [B].
    //! Outcomes are -1 for a loss, 0 for a draw and +1 for a win.
    //! Both targets use the model's floating dtype and device.
    //! Returns pre-update losses and the number of successful steps this run.
    TrainingStep TrainBatch(const torch::Tensor& observations,
                            const torch::Tensor& policyTargets,
                            const torch::Tensor& outcomes);

    //! Trains on one CPU batch from ReadTrainingBatch. For RSSP/RSBT, this overload
    //! requires a CPU float32 model because both targets are stored as float32.
    //! For other dtypes or devices, call ReadTrainingBatch, move all tensors
    //! to the model's device, cast the policy targets and outcomes to its
    //! dtype, and call the tensor overload.
    TrainingStep TrainBatch(std::istream& input);

    //! Follows symlinks and atomically replaces the checkpoint at the target.
    void SaveCheckpoint(const std::filesystem::path& weights) const;

 private:
    PolicyValueNetwork m_model;
    torch::optim::SGD m_optimizer;
    std::size_t m_steps = 0;
};
}  // namespace RosettaStone::RL

#endif  // ROSETTASTONE_RL_NATIVE_TRAINER_HPP

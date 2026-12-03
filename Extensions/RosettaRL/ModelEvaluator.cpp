// Copyright (c) 2026 Chris Ohk

#include <RosettaRL/ModelEvaluator.hpp>

#include <c10/core/InferenceMode.h>
#include <c10/core/impl/LocalDispatchKeySet.h>

#include <limits>
#include <utility>

namespace RosettaStone::RL
{
using namespace PlayMode;

ModelEvaluator::ModelEvaluator(PolicyValueNetwork model)
    : m_model(std::move(model))
{
    m_model->eval();
}

std::vector<EvaluationResult> ModelEvaluator::EvaluateBatch(
    std::span<const EvaluationInput> inputs)
{
    const c10::InferenceMode inference;
    const c10::impl::ExcludeDispatchKeyGuard noAutocast(
        c10::DispatchKey::AutocastCPU);

    std::vector<Observation> observations;
    observations.reserve(inputs.size());

    auto mask =
        torch::empty({ static_cast<std::int64_t>(inputs.size()),
                       static_cast<std::int64_t>(PolicySchema::NUM_ACTIONS) },
                     torch::kBool);
    auto* legal = mask.data_ptr<bool>();

    for (const auto& input : inputs)
    {
        observations.push_back(input.observation);

        for (const auto action : input.legalMask)
        {
            *legal++ = action != 0;
        }
    }

    const auto [logits, values] =
        m_model->forward(EncodeObservationBatch(observations));
    TORCH_CHECK(torch::isfinite(logits).all().item<bool>(),
                "Model produced non-finite logits");

    const auto probabilities =
        logits
            .masked_fill(mask.logical_not(),
                         -std::numeric_limits<float>::infinity())
            .softmax(1)
            .contiguous();
    const auto* priors = probabilities.data_ptr<float>();
    const auto* outcomes = values.data_ptr<float>();

    std::vector<EvaluationResult> result;
    result.reserve(inputs.size());

    for (std::size_t row = 0; row < inputs.size(); ++row)
    {
        result.push_back(
            { { priors, priors + PolicySchema::NUM_ACTIONS }, outcomes[row] });
        priors += PolicySchema::NUM_ACTIONS;
    }

    return result;
}
}  // namespace RosettaStone::RL

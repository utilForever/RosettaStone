// Copyright (c) 2026 Chris Ohk

#define DOCTEST_CONFIG_NO_SHORT_MACRO_NAMES
#include <doctest/doctest.h>

#include <c10/core/InferenceMode.h>
#include <torch/nn/functional/loss.h>
#include <torch/serialize.h>
#include <torch/utils.h>

#include <RosettaRL/NativeTrainer.hpp>

#include <Rosetta/PlayMode/Actions/PolicyActions.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlayReplay.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlaySample.hpp>

#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <sstream>
#include <system_error>
#include <vector>

#include "ReplayTrainingBatch.hpp"
#include "TemporaryArtifact.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

using namespace RosettaStone;
using namespace PlayMode;
using namespace RL;

DOCTEST_TEST_CASE("[NativeTrainer] - OverfitsReplayAndResumesFromSharedWeights")
{
    const auto [observations, policy, outcomes] = Tests::ReplayTrainingBatch();

    torch::manual_seed(1074);

    PolicyValueNetwork model;
    NativeTrainer trainer(model);
    double expectedPolicyLoss;
    double expectedValueLoss;
    double penalty = 0;

    {
        torch::NoGradGuard guard;
        const auto [logits, values] = model->forward(observations);

        expectedPolicyLoss =
            torch::nn::functional::cross_entropy(logits, policy).item<double>();
        expectedValueLoss =
            torch::nn::functional::mse_loss(values, outcomes).item<double>();

        for (const auto& parameter : model->parameters())
        {
            penalty += 1e-4 * parameter.square().sum().item<double>();
        }
    }

    std::stringstream batch;

    torch::save(std::vector<torch::Tensor>{ observations, policy, outcomes },
                batch);

    const auto first = trainer.TrainBatch(batch);

    DOCTEST_CHECK_EQ(first.step, 1);
    DOCTEST_CHECK_EQ(first.policyLoss, doctest::Approx(expectedPolicyLoss));
    DOCTEST_CHECK_EQ(first.valueLoss, doctest::Approx(expectedValueLoss));
    DOCTEST_CHECK_EQ(
        first.totalLoss,
        doctest::Approx(expectedPolicyLoss + expectedValueLoss + penalty));

    auto last = first;

    for (std::size_t step = 2; step <= 64; ++step)
    {
        last = trainer.TrainBatch(observations, policy, outcomes);

        DOCTEST_REQUIRE_EQ(last.step, step);
        DOCTEST_REQUIRE(std::isfinite(last.totalLoss));
    }

    DOCTEST_CHECK_LT(last.totalLoss, first.totalLoss * 0.15);
    // The soft target puts the minimum mean policy loss at 0.2812.
    DOCTEST_CHECK_LT(last.policyLoss, 0.35);
    DOCTEST_CHECK_LT(last.valueLoss, 0.02);

    Tests::TemporaryArtifact checkpoint;
    trainer.SaveCheckpoint(checkpoint.path);

    PolicyValueNetwork restored;
    restored->LoadWeights(checkpoint.path);

    const auto expected = model->forward(observations);
    const auto actual = restored->forward(observations);

    DOCTEST_CHECK(torch::allclose(expected.first.softmax(1), policy, 0, 0.1));
    DOCTEST_CHECK(torch::allclose(expected.second, outcomes, 0, 0.1));
    DOCTEST_CHECK(torch::equal(expected.first, actual.first));
    DOCTEST_CHECK(torch::equal(expected.second, actual.second));

    NativeTrainer resumed(restored);
    const auto next = trainer.TrainBatch(observations, policy, outcomes);
    const auto replayed = resumed.TrainBatch(observations, policy, outcomes);

    DOCTEST_CHECK_EQ(next.step, 65);
    DOCTEST_CHECK_EQ(replayed.step, 1);
    DOCTEST_CHECK_EQ(next.totalLoss, replayed.totalLoss);

    const auto parameters = restored->named_parameters();

    for (const auto& parameter : model->named_parameters())
    {
        DOCTEST_INFO(parameter.key());
        DOCTEST_CHECK(
            torch::equal(parameter.value(), parameters[parameter.key()]));
    }
}

DOCTEST_TEST_CASE("[NativeTrainer] - TrainsOnDetachedInferenceTargets")
{
    const auto [observations, policy, outcomes] = Tests::ReplayTrainingBatch();
    torch::Tensor inferencePolicy;

    {
        const c10::InferenceMode guard;
        inferencePolicy = policy.clone().set_requires_grad(true);
    }

    DOCTEST_REQUIRE(inferencePolicy.is_inference());

    PolicyValueNetwork model;
    NativeTrainer trainer(model);
    const auto result =
        trainer.TrainBatch(observations, inferencePolicy, outcomes);

    DOCTEST_CHECK_EQ(result.step, 1);
    DOCTEST_CHECK_FALSE(inferencePolicy.grad().defined());
}

DOCTEST_TEST_CASE("[NativeTrainer] - Float64VisitTargetsAtTheUpperBound")
{
    const auto [observations, policy, outcomes] = Tests::ReplayTrainingBatch();
    auto targets = policy.to(torch::kFloat64);
    const auto labels = outcomes.to(torch::kFloat64);

    PolicyValueNetwork model;
    model->to(torch::kFloat64);

    NativeTrainer trainer(model);

    // The second decision gives 0.75 to The Coin and the rest to End Turn.
    targets[1][PolicySchema::END_TURN] = std::nextafter(0.25001, 0.0);

    DOCTEST_CHECK_EQ(trainer.TrainBatch(observations, targets, labels).step, 1);

    targets[1][PolicySchema::END_TURN] = std::nextafter(0.25001, 1.0);

    DOCTEST_CHECK_THROWS_AS(trainer.TrainBatch(observations, targets, labels),
                            c10::Error);
}

DOCTEST_TEST_CASE("[NativeTrainer] - ReadsSelfPlayWithEofExceptions")
{
    SelfPlaySample sample;
    sample.observation.front() = ObservationSchema::VERSION;
    sample.legalMask[PolicySchema::END_TURN] = 1;
    sample.policyTarget[PolicySchema::END_TURN] = 1;
    sample.outcome = -1;

    const auto bytes = sample.Serialize();

    std::istringstream input(bytes);
    input.exceptions(std::ios::eofbit | std::ios::failbit | std::ios::badbit);

    const auto batch = ReadTrainingBatch(input);

    DOCTEST_CHECK_EQ(batch.at(2).item<float>(), sample.outcome);

    std::istringstream trailing(bytes + "x");
    trailing.exceptions(input.exceptions());

    DOCTEST_CHECK_THROWS_AS(ReadTrainingBatch(trailing), c10::Error);

    std::istringstream truncated(bytes.substr(0, bytes.size() - 1));
    truncated.exceptions(input.exceptions());

    DOCTEST_CHECK_THROWS_AS(ReadTrainingBatch(truncated),
                            std::ios_base::failure);
}

DOCTEST_TEST_CASE(
    "[NativeTrainer] - ReadsReplayBatchAndRejectsIncompleteRecords")
{
    SelfPlaySample sample;
    sample.observation.front() = ObservationSchema::VERSION;
    sample.legalMask[PolicySchema::END_TURN] = 1;
    sample.policyTarget[PolicySchema::END_TURN] = 1;
    sample.outcome = 0;

    SelfPlayEpisodeResult episode{ { PlayState::TIED, PlayState::TIED } };
    episode.provenance = SelfPlayEpisodeConfig{}.ResolveProvenance();
    episode.decisions.push_back(
        { PlayerType::PLAYER1, PolicySchema::END_TURN, sample });

    SelfPlayReplay replay(1);
    replay.AppendEpisode(episode);

    const auto bytes = replay.SampleBatch(2, 1080);

    std::istringstream input(bytes);
    input.exceptions(std::ios::eofbit | std::ios::failbit | std::ios::badbit);

    const auto batch = ReadTrainingBatch(input);

    DOCTEST_CHECK_EQ(batch.at(0).size(0), 2);
    DOCTEST_CHECK(torch::equal(batch[0][0], batch[0][1]));
    DOCTEST_CHECK(torch::equal(batch[1][0], batch[1][1]));
    DOCTEST_CHECK_EQ(batch.at(2).sum().item<float>(), 0);

    auto invalid = bytes;

    DOCTEST_SUBCASE("Partial header")
    {
        invalid.resize(8);
    }
    DOCTEST_SUBCASE("Partial record")
    {
        invalid.pop_back();
    }
    DOCTEST_SUBCASE("Missing whole record")
    {
        invalid.resize(invalid.size() - SelfPlaySample::BYTE_SIZE);
    }
    DOCTEST_SUBCASE("Trailing bytes")
    {
        invalid += 'x';
    }
    DOCTEST_SUBCASE("Unknown batch version")
    {
        invalid[4] = 2;
    }
    DOCTEST_SUBCASE("Unknown sample version")
    {
        invalid[12 + 4] = 2;
    }
    DOCTEST_SUBCASE("Invalid last sample")
    {
        invalid[12 + SelfPlaySample::BYTE_SIZE] = 'X';
    }
    DOCTEST_SUBCASE("Episode is not a batch")
    {
        invalid = SelfPlayReplay::SerializeEpisode(episode);
    }

    std::istringstream rejected(invalid);
    rejected.exceptions(input.exceptions());

    DOCTEST_CHECK_THROWS_AS(ReadTrainingBatch(rejected), std::invalid_argument);
}

DOCTEST_TEST_CASE("[NativeTrainer] - CheckpointFollowsRelativeSymlink")
{
    Tests::TemporaryArtifact directory;

    DOCTEST_REQUIRE(std::filesystem::create_directory(directory.path));

    Tests::TemporaryArtifact target{ directory.path / "round-1.pt" };
    Tests::TemporaryArtifact link;

    const auto relative = directory.path.filename() / target.path.filename();
    std::error_code error;
    std::filesystem::create_symlink(relative, link.path, error);

#ifdef _WIN32
    if (error ==
            std::error_code(ERROR_PRIVILEGE_NOT_HELD, std::system_category()) ||
        error == std::errc::operation_not_permitted)
    {
        DOCTEST_MESSAGE(
            "Creating a symlink requires Windows symlink privileges");
        return;
    }
#endif

    DOCTEST_REQUIRE_MESSAGE(!error, error.message());

    PolicyValueNetwork model;

    DOCTEST_SUBCASE("Resume an existing checkpoint")
    {
        model->SaveWeights(target.path);
        torch::NoGradGuard guard;
        model->named_parameters()["value.bias"].add_(1);
    }
    DOCTEST_SUBCASE("Create the first checkpoint")
    {
        DOCTEST_REQUIRE_FALSE(std::filesystem::exists(target.path));
    }

    NativeTrainer(model).SaveCheckpoint(link.path);

    DOCTEST_REQUIRE(std::filesystem::is_symlink(link.path));
    DOCTEST_CHECK(std::filesystem::read_symlink(link.path) == relative);

    PolicyValueNetwork restored;
    restored->LoadWeights(target.path);

    DOCTEST_CHECK(torch::equal(model->named_parameters()["value.bias"],
                               restored->named_parameters()["value.bias"]));
}

DOCTEST_TEST_CASE("[NativeTrainer] - RejectsInvalidBatchesBeforeUpdating")
{
    const auto observations =
        EncodeObservationBatch(std::array<Observation, 2>{});

    auto policy = torch::zeros({ 2, PolicySchema::NUM_ACTIONS });
    policy.select(1, PolicySchema::END_TURN).fill_(1);

    const auto outcomes = torch::zeros({ 2 });
    PolicyValueNetwork model;
    NativeTrainer trainer(model);

    trainer.TrainBatch(observations, policy, outcomes);

    std::vector<torch::Tensor> before;

    for (const auto& parameter : model->parameters())
    {
        before.push_back(parameter.detach().clone());
    }

    std::stringstream incomplete;

    torch::save(std::vector<torch::Tensor>{ observations, policy }, incomplete);

    DOCTEST_CHECK_THROWS_AS(trainer.TrainBatch(incomplete), c10::Error);
    DOCTEST_CHECK_THROWS_AS(
        trainer.TrainBatch(observations[0], policy, outcomes), c10::Error);
    DOCTEST_CHECK_THROWS_AS(
        trainer.TrainBatch(observations, policy.narrow(1, 0, 1), outcomes),
        c10::Error);
    DOCTEST_CHECK_THROWS_AS(
        trainer.TrainBatch(observations, policy, outcomes.unsqueeze(1)),
        c10::Error);
    DOCTEST_CHECK_THROWS_AS(
        trainer.TrainBatch(observations, policy, outcomes.to(torch::kInt32)),
        c10::Error);
    DOCTEST_CHECK_THROWS_AS(
        trainer.TrainBatch(observations.narrow(0, 0, 0), policy.narrow(0, 0, 0),
                           outcomes.narrow(0, 0, 0)),
        c10::Error);

    auto badPolicy = policy.clone();
    badPolicy[1][0] = std::numeric_limits<float>::quiet_NaN();

    DOCTEST_CHECK_THROWS_AS(
        trainer.TrainBatch(observations, badPolicy, outcomes), c10::Error);

    badPolicy[1][0] = 2;
    badPolicy[1][1] = -1;

    DOCTEST_CHECK_THROWS_AS(
        trainer.TrainBatch(observations, badPolicy, outcomes), c10::Error);

    badPolicy[1][1] = 0;

    DOCTEST_CHECK_THROWS_AS(
        trainer.TrainBatch(observations, badPolicy, outcomes), c10::Error);

    auto badOutcomes = outcomes.clone();

    for (const float invalid :
         { -2.0f, -0.5f, 0.5f, std::numeric_limits<float>::infinity(),
           std::numeric_limits<float>::quiet_NaN() })
    {
        DOCTEST_CAPTURE(invalid);
        badOutcomes[1] = invalid;
        DOCTEST_CHECK_THROWS_AS(
            trainer.TrainBatch(observations, policy, badOutcomes), c10::Error);
    }

    const auto after = model->parameters();

    for (std::size_t i = 0; i < after.size(); ++i)
    {
        DOCTEST_CHECK(torch::equal(before[i], after[i]));
    }

    DOCTEST_CHECK_EQ(trainer.TrainBatch(observations, policy, outcomes).step,
                     2);
}

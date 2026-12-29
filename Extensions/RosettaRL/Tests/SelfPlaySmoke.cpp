// Copyright (c) 2026 Chris Ohk

#include <ATen/Parallel.h>
#include <torch/serialize.h>

#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlayReplay.hpp>
#include <RosettaRL/NativeTrainer.hpp>

#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>

using namespace RosettaStone::PlayMode;
using namespace RosettaStone::RL;

// A real episode, its sampled batch and native tensors for the Python smoke
// test.
int main(int argc, char** argv)
{
    try
    {
        TORCH_CHECK(argc == 4,
                    "Usage: RosettaRLSelfPlaySmoke episode.rsep batch.rsbt "
                    "reference.pt");
        at::set_num_threads(1);

        SelfPlayEpisodeConfig config;
        config.gameSeed = 1080;
        config.searchSeed = 42;
        config.searchLimits = { 2, 1 };
        config.maxDecisions = 100;
        config.rootNoise.fraction = 0.0;
        config.temperatureTurns = 0;

        UniformEvaluator evaluator;
        const auto episode = RunSelfPlayEpisode(config, evaluator);
        TORCH_CHECK(!episode.truncated && !episode.decisions.empty(),
                    "Smoke episode must finish");

        const auto serialized = SelfPlayReplay::SerializeEpisode(episode);
        {
            std::ofstream output(argv[1], std::ios::binary);
            output.exceptions(std::ios::failbit | std::ios::badbit);
            output.write(serialized.data(),
                         static_cast<std::streamsize>(serialized.size()));
            output.close();
        }

        std::ifstream input(argv[1], std::ios::binary);
        TORCH_CHECK(input.is_open(), "Cannot open serialized episode");

        const std::string restored(std::istreambuf_iterator<char>(input), {});
        TORCH_CHECK(restored == serialized, "Episode write was incomplete");

        SelfPlayReplay replay(episode.decisions.size());
        replay.AppendEpisode(restored);

        TORCH_CHECK(replay.GetSize() == episode.decisions.size(),
                    "Replay must retain the complete episode");

        const auto bytes = replay.SampleBatch(16, 1080);
        {
            std::ofstream output(argv[2], std::ios::binary);
            output.exceptions(std::ios::failbit | std::ios::badbit);
            output.write(bytes.data(),
                         static_cast<std::streamsize>(bytes.size()));
            output.close();
        }

        std::ifstream batchInput(argv[2], std::ios::binary);
        const auto batch = ReadTrainingBatch(batchInput);
        const auto samples = SelfPlayReplay::DeserializeBatch(bytes);

        for (std::size_t i = 0; i < samples.size(); ++i)
        {
            const auto& sample = samples[i];
            TORCH_CHECK(
                torch::equal(batch[0][i],
                             torch::tensor(at::ArrayRef(sample.observation),
                                           torch::kInt32)),
                "Native observation differs from replay");
            TORCH_CHECK(
                torch::equal(batch[1][i],
                             torch::tensor(at::ArrayRef(sample.policyTarget),
                                           torch::kFloat32)),
                "Native policy differs from replay");
            TORCH_CHECK(batch[2][i].item<float>() == sample.outcome,
                        "Native outcome differs from replay");
        }

        torch::serialize::OutputArchive reference;
        reference.write("observations", batch[0], true);
        reference.write("policy", batch[1], true);
        reference.write("outcomes", batch[2], true);
        reference.save_to(argv[3]);

        PolicyValueNetwork model;
        NativeTrainer trainer(model);

        std::istringstream trainingInput(bytes);
        TORCH_CHECK(trainer.TrainBatch(trainingInput).step == 1,
                    "Native trainer did not consume the replay batch");

        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

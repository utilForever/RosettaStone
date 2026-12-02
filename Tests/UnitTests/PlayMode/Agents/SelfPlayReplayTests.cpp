// Copyright (c) 2026 Chris Ohk

#include "doctest_proxy.hpp"

#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlayReplay.hpp>

#include <initializer_list>
#include <limits>
#include <set>

using namespace RosettaStone;
using namespace PlayMode;

namespace
{
SelfPlayEpisodeResult Episode(std::initializer_list<int> turns)
{
    SelfPlayEpisodeResult episode{ { PlayState::WON, PlayState::LOST } };

    for (const auto turn : turns)
    {
        SelfPlaySample sample;
        sample.observation.front() = ObservationSchema::VERSION;
        sample.observation[1] = turn;
        sample.legalMask[PolicySchema::END_TURN] = 1;
        sample.policyTarget[PolicySchema::END_TURN] = 1;
        sample.outcome = 1;

        episode.decisions.push_back(
            { PlayerType::PLAYER1, PolicySchema::END_TURN, sample });
    }

    return episode;
}

std::set<int> SampleTurns(const SelfPlayReplay& replay)
{
    std::set<int> turns;

    for (const auto& sample :
         SelfPlayReplay::DeserializeBatch(replay.SampleBatch(128, 1080)))
    {
        turns.insert(sample.observation[1]);
    }

    return turns;
}
}  // namespace

TEST_CASE("[SelfPlayReplay] - BoundedFifoAndSeededSampling")
{
    CHECK_THROWS_AS(SelfPlayReplay(0), std::invalid_argument);

    SelfPlayReplay replay(3);

    CHECK_EQ(replay.GetCapacity(), 3);
    CHECK_EQ(replay.GetSize(), 0);
    CHECK_THROWS_AS(replay.SampleBatch(1, 0), std::invalid_argument);

    replay.AppendEpisode(Episode({ 1, 2 }));

    CHECK_EQ(replay.GetSize(), 2);
    CHECK(SampleTurns(replay) == std::set<int>{ 1, 2 });

    replay.AppendEpisode(Episode({ 3 }));

    CHECK_EQ(replay.GetSize(), 3);
    CHECK(SampleTurns(replay) == std::set<int>{ 1, 2, 3 });

    replay.AppendEpisode(Episode({ 4, 5 }));

    CHECK_EQ(replay.GetSize(), 3);
    CHECK(SampleTurns(replay) == std::set<int>{ 3, 4, 5 });

    replay.AppendEpisode(Episode({ 6, 7, 8, 9 }));

    CHECK_EQ(replay.GetSize(), 3);
    CHECK(SampleTurns(replay) == std::set<int>{ 7, 8, 9 });

    SelfPlayReplay same(3);
    same.AppendEpisode(Episode({ 7, 8, 9 }));

    const auto ambient = Random::engine();
    const auto batch = replay.SampleBatch(16, 42);

    CHECK_EQ(batch, replay.SampleBatch(16, 42));
    CHECK_EQ(batch, same.SampleBatch(16, 42));
    CHECK_NE(batch, replay.SampleBatch(16, 43));
    CHECK(Random::engine() == ambient);
    CHECK_EQ(SelfPlayReplay::DeserializeBatch(batch).size(), 16);
    CHECK_THROWS_AS(replay.SampleBatch(0, 42), std::invalid_argument);
    CHECK_THROWS_AS(
        replay.SampleBatch(std::numeric_limits<std::size_t>::max(), 42),
        std::invalid_argument);

    SelfPlayReplay one(1);
    one.AppendEpisode(Episode({ 1, 2 }));

    CHECK_EQ(one.GetSize(), 1);
    CHECK(SampleTurns(one) == std::set<int>{ 2 });
}

TEST_CASE("[SelfPlayReplay] - RejectsInvalidEpisodesAtomically")
{
    SelfPlayReplay replay(2);
    replay.AppendEpisode(Episode({ 1, 2 }));

    const auto before = replay.SampleBatch(16, 42);
    auto episode = Episode({ 3, 4, 5 });

    SUBCASE("Cutoff")
    {
        episode.truncated = true;
    }
    SUBCASE("Ongoing")
    {
        episode.outcomes[0] = PlayState::PLAYING;
    }
    SUBCASE("Two winners")
    {
        episode.outcomes[1] = PlayState::WON;
    }
    SUBCASE("Empty")
    {
        episode.decisions.clear();
    }
    SUBCASE("Wrong seat")
    {
        episode.decisions.back().player = PlayerType::INVALID;
    }
    SUBCASE("Action out of bounds")
    {
        episode.decisions.back().actionIndex = PolicySchema::NUM_ACTIONS;
    }
    SUBCASE("Illegal action")
    {
        episode.decisions.back().actionIndex = 1;
    }
    SUBCASE("Wrong perspective")
    {
        episode.decisions.back().sample.outcome = -1;
    }
    SUBCASE("Pending outcome")
    {
        episode.decisions.back().sample.outcome =
            std::numeric_limits<float>::quiet_NaN();
    }
    SUBCASE("Invalid last sample")
    {
        episode.decisions.back().sample.policyTarget[0] = 0;
    }
    SUBCASE("Invalid sample that would be evicted")
    {
        episode.decisions.front().sample.policyTarget[1] = 1;
    }

    CHECK_THROWS_AS(replay.AppendEpisode(episode), std::invalid_argument);
    CHECK_EQ(replay.GetSize(), 2);
    CHECK_EQ(replay.SampleBatch(16, 42), before);
}

TEST_CASE("[SelfPlayReplay] - FramingVersionsAndInterruptedWrites")
{
    SelfPlayReplay replay(1);
    replay.AppendEpisode(Episode({ 1 }));

    const auto before = replay.SampleBatch(1, 42);
    const auto episode = Episode({ 2, 3 });
    auto bytes = SelfPlayReplay::SerializeEpisode(episode);

    CHECK_EQ(bytes.size(),
             SelfPlayReplay::HEADER_SIZE + 2 * SelfPlaySample::BYTE_SIZE);
    CHECK_EQ(
        bytes.substr(SelfPlayReplay::HEADER_SIZE, SelfPlaySample::BYTE_SIZE),
        episode.decisions.front().sample.Serialize());

    SUBCASE("Partial header")
    {
        bytes.resize(8);
    }
    SUBCASE("Partial last sample")
    {
        bytes.pop_back();
    }
    SUBCASE("Missing whole last sample")
    {
        bytes.resize(SelfPlayReplay::HEADER_SIZE + SelfPlaySample::BYTE_SIZE);
    }
    SUBCASE("Trailing byte")
    {
        bytes += 'x';
    }
    SUBCASE("Wrong magic")
    {
        bytes[0] = 'X';
    }
    SUBCASE("Unknown envelope version")
    {
        bytes[4] = 2;
    }
    SUBCASE("Zero records")
    {
        bytes[8] = 0;
    }
    SUBCASE("Huge count")
    {
        bytes.replace(8, 4, 4, '\xff');
    }
    SUBCASE("Unknown sample version")
    {
        bytes[12 + 4] = 2;
    }
    SUBCASE("Unknown policy version")
    {
        bytes[12 + 8] = 2;
    }
    SUBCASE("Unknown observation version")
    {
        bytes[12 + 12] = 2;
    }
    SUBCASE("Invalid last record")
    {
        bytes[12 + SelfPlaySample::BYTE_SIZE] = 'X';
    }
    SUBCASE("Batch is not an episode")
    {
        bytes = before;
    }

    CHECK_THROWS_AS(replay.AppendEpisode(bytes), std::invalid_argument);
    CHECK_EQ(replay.SampleBatch(1, 42), before);

    if (bytes != before)
    {
        if (bytes.starts_with(SelfPlayReplay::EPISODE_MAGIC))
        {
            bytes.replace(0, 4, SelfPlayReplay::BATCH_MAGIC);
        }

        CHECK_THROWS_AS(SelfPlayReplay::DeserializeBatch(bytes),
                        std::invalid_argument);
    }
}

TEST_CASE("[SelfPlayReplay] - DrawsAndBothPlayerPerspectives")
{
    auto episode = Episode({ 1, 2 });
    episode.decisions.back().player = PlayerType::PLAYER2;
    episode.decisions.back().sample.outcome = -1;

    SUBCASE("Win and loss")
    {
    }
    SUBCASE("Draw")
    {
        episode.outcomes = { PlayState::TIED, PlayState::TIED };

        for (auto& decision : episode.decisions)
        {
            decision.sample.outcome = 0;
        }
    }

    SelfPlayReplay replay(2);
    replay.AppendEpisode(SelfPlayReplay::SerializeEpisode(episode));

    for (const auto& sample :
         SelfPlayReplay::DeserializeBatch(replay.SampleBatch(16, 42)))
    {
        const auto index = sample.observation[1] - 1;
        CHECK_EQ(sample.Serialize(),
                 episode.decisions[index].sample.Serialize());
    }
}

// Copyright (c) 2026 Chris Ohk

#include "doctest_proxy.hpp"

#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <utility>

using namespace RosettaStone;
using namespace PlayMode;

namespace
{
void CheckEpisode(const SelfPlayEpisodeConfig& config,
                  const SelfPlayEpisodeResult& episode)
{
    ReplayGame replay(FixedDeckMirrorConfig(config.startPlayer),
                      config.gameSeed);

    for (const auto& decision : episode.decisions)
    {
        REQUIRE_EQ(replay.GetOutcome(PlayerType::PLAYER1), PlayState::PLAYING);
        CHECK_EQ(decision.player, replay.GetCurrentPlayer()->playerType);
        CHECK(decision.sample.observation ==
              FlattenObservation(EncodeObservation(replay.GetGame())));

        const PolicyActions policy(replay.GetGame());

        CHECK(decision.sample.legalMask == policy.GetLegalMask());
        CHECK(IsNormalizedVisitPolicy(decision.sample.policyTarget));
        REQUIRE_LT(decision.actionIndex, PolicySchema::NUM_ACTIONS);
        CHECK_EQ(decision.sample.legalMask[decision.actionIndex], 1);
        CHECK_GT(decision.sample.policyTarget[decision.actionIndex], 0.0f);

        bool onlyLegalMass = true;

        for (std::size_t index = 0; index < PolicySchema::NUM_ACTIONS; ++index)
        {
            if (!decision.sample.legalMask[index])
            {
                onlyLegalMass &= decision.sample.policyTarget[index] == 0.0f;
            }
        }

        CHECK(onlyLegalMass);
        CHECK_NOTHROW(replay.ApplyAction(policy.Decode(decision.actionIndex)));
    }

    CHECK_EQ(episode.outcomes[0], replay.GetOutcome(PlayerType::PLAYER1));
    CHECK_EQ(episode.outcomes[1], replay.GetOutcome(PlayerType::PLAYER2));

    for (const auto& decision : episode.decisions)
    {
        if (episode.truncated)
        {
            CHECK(std::isnan(decision.sample.outcome));
            CHECK_THROWS_AS(decision.sample.Serialize(), std::invalid_argument);
        }
        else
        {
            CHECK_EQ(decision.sample.outcome,
                     SelfPlayOutcome(replay, decision.player));

            CHECK_NOTHROW(decision.sample.Serialize());
        }
    }
}

class PlayingEvaluator final : public BatchedEvaluator
{
 private:
    std::vector<EvaluationResult> EvaluateBatch(
        std::span<const EvaluationInput> inputs) override
    {
        std::vector<EvaluationResult> results;

        for (const auto& input : inputs)
        {
            EvaluationResult result{ std::vector<float>(
                PolicySchema::NUM_ACTIONS) };
            std::size_t selected = PolicySchema::END_TURN;

            for (std::size_t index = 1; index < PolicySchema::NUM_ACTIONS;
                 ++index)
            {
                if (input.legalMask[index])
                {
                    selected = index;
                    break;
                }
            }

            result.priors[selected] = 1.0f;
            results.push_back(std::move(result));
        }

        return results;
    }
};

class EndTurnRecordingEvaluator final : public BatchedEvaluator
{
 public:
    std::vector<Observation> observations;

 private:
    std::vector<EvaluationResult> EvaluateBatch(
        std::span<const EvaluationInput> inputs) override
    {
        std::vector<EvaluationResult> results;

        for (const auto& input : inputs)
        {
            observations.push_back(input.observation);

            EvaluationResult result{ std::vector<float>(
                PolicySchema::NUM_ACTIONS) };

            result.priors[PolicySchema::END_TURN] = 1.0f;
            results.push_back(std::move(result));
        }

        return results;
    }
};
}  // namespace

TEST_CASE("[SelfPlayEpisode] - FixedMirrorFixtureAndKeepAllMulligan")
{
    const std::map<std::string, int> expected{
        { "CS2_168", 2 }, { "CS2_171", 2 }, { "CS2_172", 2 }, { "CS2_120", 2 },
        { "CS2_173", 2 }, { "CS2_125", 2 }, { "CS2_118", 2 }, { "CS2_182", 2 },
        { "CS2_179", 2 }, { "CS2_119", 2 }, { "CS2_200", 2 }, { "CS2_201", 2 },
        { "CS2_131", 2 }, { "CS2_029", 2 }, { "CS2_032", 2 }
    };

    for (const auto starter : { PlayerType::PLAYER1, PlayerType::PLAYER2 })
    {
        const auto config = FixedDeckMirrorConfig(starter);

        CHECK_EQ(config.formatType, FormatType::WILD);
        CHECK_EQ(config.startPlayer, starter);
        CHECK_EQ(config.player1Class, CardClass::MAGE);
        CHECK_EQ(config.player2Class, CardClass::MAGE);
        CHECK(config.player1Deck == config.player2Deck);
        CHECK(config.doShuffle);
        CHECK(config.skipMulligan);
        CHECK_FALSE(config.doFillDecks);

        std::map<std::string, int> actual;

        for (const auto* card : config.player1Deck)
        {
            REQUIRE(card);
            CHECK(card->IsCollectible());
            ++actual[card->id];
        }

        CHECK(actual == expected);
    }
}

TEST_CASE("[SelfPlayEpisode] - DeterministicUniformEpisode")
{
    for (const auto starter : { PlayerType::PLAYER1, PlayerType::PLAYER2 })
    {
        SelfPlayEpisodeConfig config;
        config.gameSeed = 1078;
        config.searchSeed = 42;
        config.startPlayer = starter;
        config.searchLimits = { 2, 1 };
        config.maxDecisions = 100;

        UniformEvaluator evaluator;
        const auto ambient = Random::engine();
        const auto episode = RunSelfPlayEpisode(config, evaluator);

        CHECK(Random::engine() == ambient);
        REQUIRE_FALSE(episode.truncated);
        REQUIRE_FALSE(episode.decisions.empty());
        CHECK(((episode.outcomes[0] == PlayState::WON &&
                episode.outcomes[1] == PlayState::LOST) ||
               (episode.outcomes[0] == PlayState::LOST &&
                episode.outcomes[1] == PlayState::WON)));
        CheckEpisode(config, episode);

        // A terminal decision at the cap takes precedence over truncation.
        config.maxDecisions = episode.decisions.size();

        Random::discard(17);

        const auto changedAmbient = Random::engine();
        const auto repeated = RunSelfPlayEpisode(config, evaluator);

        CHECK(Random::engine() == changedAmbient);

        Random::engine() = ambient;

        CHECK_FALSE(repeated.truncated);
        CHECK(episode.outcomes == repeated.outcomes);
        REQUIRE_EQ(episode.decisions.size(), repeated.decisions.size());

        for (std::size_t i = 0; i < episode.decisions.size(); ++i)
        {
            CHECK_EQ(episode.decisions[i].player, repeated.decisions[i].player);
            CHECK_EQ(episode.decisions[i].actionIndex,
                     repeated.decisions[i].actionIndex);
            CHECK_EQ(episode.decisions[i].sample.Serialize(),
                     repeated.decisions[i].sample.Serialize());
        }
    }
}

TEST_CASE("[SelfPlayEpisode] - PlaysAndConsecutiveDecisionsKeepDrawKnowledge")
{
    SelfPlayEpisodeConfig config;
    config.gameSeed = 1078;
    config.searchSeed = 19;
    config.searchLimits = { 2, 1 };
    config.maxDecisions = 128;

    PlayingEvaluator evaluator;
    const auto episode = RunSelfPlayEpisode(config, evaluator);

    REQUIRE_FALSE(episode.truncated);
    CheckEpisode(config, episode);
    CHECK(std::ranges::any_of(episode.decisions, [](const auto& decision) {
        return decision.actionIndex >= PolicySchema::PLAY_CARD &&
               decision.actionIndex < PolicySchema::ATTACK;
    }));
    CHECK(std::ranges::any_of(episode.decisions, [](const auto& decision) {
        return decision.actionIndex >= PolicySchema::ATTACK &&
               decision.actionIndex < PolicySchema::HERO_POWER;
    }));
    CHECK(std::ranges::adjacent_find(episode.decisions,
                                     [](const auto& left, const auto& right) {
                                         return left.player == right.player;
                                     }) != episode.decisions.end());
}

TEST_CASE("[SelfPlayEpisode] - OpponentPrivateDrawsStayUnknownToSearch")
{
    for (const auto starter : { PlayerType::PLAYER1, PlayerType::PLAYER2 })
    {
        SelfPlayEpisodeConfig config;
        config.gameSeed = 1078;
        config.searchSeed = 42;
        config.startPlayer = starter;
        config.searchLimits = { 16, 1 };
        config.maxDecisions = 2;

        EndTurnRecordingEvaluator evaluator;
        const auto episode = RunSelfPlayEpisode(config, evaluator);

        REQUIRE(episode.truncated);
        REQUIRE_EQ(episode.decisions.size(), 2);

        for (const auto& decision : episode.decisions)
        {
            REQUIRE_EQ(decision.actionIndex, PolicySchema::END_TURN);
        }

        // Turn-three leaves belong to the second actor's search. The runner
        // saw these four cards on turn one, but that actor has not seen them.
        // Exclude the new fifth draw: it can vary even if the first four leak.
        std::array<std::set<int>, 4> openingDraws;

        for (const auto& observation : evaluator.observations)
        {
            if (observation.turn[ObservationSchema::TURN_NUMBER] == 3)
            {
                for (std::size_t slot = 0; slot < openingDraws.size(); ++slot)
                {
                    openingDraws[slot].insert(
                        observation.hand[slot][ObservationSchema::CARD_ID]);
                }
            }
        }

        for (const auto& candidates : openingDraws)
        {
            CHECK_GT(candidates.size(), 1);
        }
    }
}

TEST_CASE("[SelfPlayEpisode] - SafetyCutoffAndInvalidSettings")
{
    SelfPlayEpisodeConfig config;
    config.searchLimits = { 2, 1 };
    config.maxDecisions = 1;

    UniformEvaluator evaluator;
    const auto episode = RunSelfPlayEpisode(config, evaluator);

    REQUIRE(episode.truncated);
    REQUIRE_EQ(episode.decisions.size(), 1);
    CHECK_EQ(episode.outcomes[0], PlayState::PLAYING);
    CHECK_EQ(episode.outcomes[1], PlayState::PLAYING);
    CheckEpisode(config, episode);

    for (const auto starter : { PlayerType::INVALID, PlayerType::RANDOM })
    {
        auto invalid = config;
        invalid.startPlayer = starter;

        CHECK_THROWS_AS(RunSelfPlayEpisode(invalid, evaluator),
                        std::invalid_argument);
    }

    for (std::size_t simulations : { 0, 1 })
    {
        auto invalid = config;
        invalid.searchLimits.maxSimulations = simulations;

        CHECK_THROWS_AS(RunSelfPlayEpisode(invalid, evaluator),
                        std::invalid_argument);
    }

    for (const double exploration :
         { -1.0, std::numeric_limits<double>::infinity(),
           std::numeric_limits<double>::quiet_NaN() })
    {
        auto invalid = config;
        invalid.exploration = exploration;

        CHECK_THROWS_AS(RunSelfPlayEpisode(invalid, evaluator),
                        std::invalid_argument);
    }

    auto invalid = config;
    invalid.searchLimits.maxDepth = 0;

    CHECK_THROWS_AS(RunSelfPlayEpisode(invalid, evaluator),
                    std::invalid_argument);

    invalid = config;
    invalid.maxDecisions = 0;

    CHECK_THROWS_AS(RunSelfPlayEpisode(invalid, evaluator),
                    std::invalid_argument);
}

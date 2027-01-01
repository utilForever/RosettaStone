// Copyright (c) 2026 Chris Ohk

#include "doctest_proxy.hpp"

#include <Rosetta/PlayMode/Agents/Arena.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>
#include <Rosetta/PlayMode/Decks/DeckManifest.hpp>

#include <utility>

using namespace RosettaStone;
using namespace PlayMode;

namespace
{
class EndTurnEvaluator final : public BatchedEvaluator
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

TEST_CASE("[Arena] - WinsDrawsLossesAndHalfPointScore")
{
    ArenaResult result;

    CHECK_EQ(result.GetWins(), 0);
    CHECK_EQ(result.GetDraws(), 0);
    CHECK_EQ(result.GetLosses(), 0);
    CHECK_EQ(result.GetScore(), 0.0);

    for (const auto outcome :
         { PlayState::WON, PlayState::TIED, PlayState::LOST, PlayState::WON })
    {
        result.games.push_back({ {}, PlayerType::PLAYER1, outcome, 1 });
    }

    CHECK_EQ(result.GetWins(), 2);
    CHECK_EQ(result.GetDraws(), 1);
    CHECK_EQ(result.GetLosses(), 1);
    CHECK_EQ(result.GetScore(), 0.625);
}

TEST_CASE("[Arena] - PairedSeedsSwapEvaluatorsWithIdenticalSearchSettings")
{
    const auto checkSeats = [](ArenaConfig config, PlayerType starter) {
        CAPTURE(starter);

        config.startPlayer = starter;
        config.searchLimits = { 2, 1 };
        config.exploration = 1.75;
        config.maxDecisions = 100;

        EndTurnEvaluator candidate;
        EndTurnEvaluator incumbent;
        const auto arena = RunArena(config, candidate, incumbent);

        REQUIRE_EQ(arena.games.size(), 2 * config.seeds.size());
        CHECK_EQ(arena.GetWins(), config.seeds.size());
        CHECK_EQ(arena.GetLosses(), config.seeds.size());
        CHECK_EQ(arena.GetDraws(), 0);
        CHECK_EQ(arena.GetScore(), 0.5);
        CHECK_EQ(arena.config.startPlayer, config.startPlayer);
        CHECK_EQ(arena.config.matchup.player1DeckID,
                 config.matchup.player1DeckID);
        CHECK_EQ(arena.config.matchup.player2DeckID,
                 config.matchup.player2DeckID);
        CHECK_EQ(arena.config.searchLimits.maxSimulations, 2);
        CHECK_EQ(arena.config.searchLimits.maxDepth, 1);
        CHECK_EQ(arena.config.exploration, config.exploration);
        CHECK_EQ(arena.config.maxDecisions, config.maxDecisions);
        REQUIRE_EQ(arena.config.seeds.size(), config.seeds.size());

        std::vector<Observation> candidateExpected;
        std::vector<Observation> incumbentExpected;

        for (std::size_t pair = 0; pair < config.seeds.size(); ++pair)
        {
            const auto seed = config.seeds[pair];

            CHECK_EQ(arena.config.seeds[pair].gameSeed, seed.gameSeed);
            CHECK_EQ(arena.config.seeds[pair].searchSeed, seed.searchSeed);

            SelfPlayEpisodeConfig episodeConfig;
            episodeConfig.gameSeed = seed.gameSeed;
            episodeConfig.searchSeed = seed.searchSeed;
            episodeConfig.startPlayer = starter;
            episodeConfig.matchup = config.matchup;
            episodeConfig.searchLimits = config.searchLimits;
            episodeConfig.exploration = config.exploration;
            episodeConfig.maxDecisions = config.maxDecisions;
            episodeConfig.evaluation = true;

            EndTurnEvaluator player1;
            EndTurnEvaluator player2;
            const auto episode =
                RunSelfPlayEpisode(episodeConfig, player1, player2);

            REQUIRE_FALSE(episode.truncated);
            // With two simulations, every nonterminal End Turn leaf is
            // evaluated once; the final terminal leaf bypasses evaluation.
            CHECK_EQ(player1.observations.size() + player2.observations.size(),
                     2 * episode.decisions.size() - 1);

            for (std::size_t leg = 0; leg < 2; ++leg)
            {
                const auto& game = arena.games[2 * pair + leg];
                const auto seat =
                    leg == 0 ? PlayerType::PLAYER1 : PlayerType::PLAYER2;

                CHECK_EQ(game.seed.gameSeed, seed.gameSeed);
                CHECK_EQ(game.seed.searchSeed, seed.searchSeed);
                CHECK_EQ(game.candidateSeat, seat);
                CHECK_EQ(game.decisions, episode.decisions.size());
                CHECK_EQ(game.outcome, episode.outcomes[leg]);
                // Both agents pass: the second player exhausts its deck first.
                CHECK_EQ(game.outcome,
                         seat == starter ? PlayState::WON : PlayState::LOST);
            }

            candidateExpected.insert(candidateExpected.end(),
                                     player1.observations.begin(),
                                     player1.observations.end());
            candidateExpected.insert(candidateExpected.end(),
                                     player2.observations.begin(),
                                     player2.observations.end());
            incumbentExpected.insert(incumbentExpected.end(),
                                     player2.observations.begin(),
                                     player2.observations.end());
            incumbentExpected.insert(incumbentExpected.end(),
                                     player1.observations.begin(),
                                     player1.observations.end());
        }

        CHECK(candidate.observations == candidateExpected);
        CHECK(incumbent.observations == incumbentExpected);
    };

    const auto& manifests = GetSupportedDeckManifests();

    for (const auto& first : manifests)
    {
        for (const auto& second : manifests)
        {
            CAPTURE(first.id);
            CAPTURE(second.id);

            ArenaConfig config;

            if (first.id == config.matchup.player1DeckID &&
                second.id == config.matchup.player2DeckID)
            {
                config.seeds = { { 1082, 42 }, { 1083, 7 } };
            }
            else
            {
                config.matchup = { first.id, second.id };
                config.seeds = { { 1130, 42 } };
            }

            checkSeats(config, PlayerType::PLAYER1);
            checkSeats(config, PlayerType::PLAYER2);
        }
    }
}

TEST_CASE("[Arena] - GreedyIncumbentSkipsSearchInBothSeats")
{
    ArenaConfig config;
    config.seeds = { { 1082, 42 } };
    config.searchLimits = { 2, 1 };
    config.incumbentPolicyOnly = true;

    EndTurnEvaluator candidate;
    EndTurnEvaluator incumbent;

    const auto arena = RunArena(config, candidate, incumbent);
    REQUIRE_EQ(arena.games.size(), 2);

    const auto decisions = arena.games[0].decisions;
    REQUIRE_GT(decisions, 1);
    CHECK_EQ(arena.games[1].decisions, decisions);
    CHECK_EQ(arena.candidate.decisions, decisions);
    CHECK_EQ(arena.incumbent.decisions, decisions);
    CHECK_GE(arena.candidate.decisionSeconds, 0.0);
    CHECK_GE(arena.incumbent.decisionSeconds, 0.0);

    // Both agents pass. Only the searcher's terminal leaf skips evaluation.
    CHECK_EQ(candidate.observations.size(), 2 * decisions - 1);
    REQUIRE_EQ(incumbent.observations.size(), decisions);

    constexpr auto turnNumber = ObservationSchema::TURN_NUMBER;
    CHECK_EQ(incumbent.observations.front().turn[turnNumber], 2);
    CHECK_EQ(incumbent.observations[decisions / 2].turn[turnNumber], 1);
}

TEST_CASE("[Arena] - GreedyPolicyRequiresEvaluationAndAConcreteSeat")
{
    SelfPlayEpisodeConfig config;
    config.policyOnlySeat = PlayerType::PLAYER1;

    UniformEvaluator evaluator;
    CHECK_THROWS_AS(RunSelfPlayEpisode(config, evaluator),
                    std::invalid_argument);

    config.evaluation = true;
    config.policyOnlySeat = PlayerType::RANDOM;
    CHECK_THROWS_AS(RunSelfPlayEpisode(config, evaluator),
                    std::invalid_argument);
}

TEST_CASE("[Arena] - UniformBaselineIsReproducibleWithoutAmbientRandomness")
{
    ArenaConfig config;
    config.seeds = { { 1082, 42 } };
    config.searchLimits = { 2, 1 };
    config.maxDecisions = 100;

    EndTurnEvaluator candidate;
    UniformEvaluator incumbent;

    const auto ambient = Random::engine();
    const auto first = RunArena(config, candidate, incumbent);

    CHECK(Random::engine() == ambient);

    Random::discard(17);

    const auto changedAmbient = Random::engine();
    const auto repeated = RunArena(config, candidate, incumbent);

    CHECK(Random::engine() == changedAmbient);

    Random::engine() = ambient;

    REQUIRE_EQ(first.games.size(), 2);
    REQUIRE_EQ(first.games.size(), repeated.games.size());
    CHECK_EQ(first.GetWins(), 1);
    CHECK_EQ(first.GetLosses(), 1);
    CHECK_EQ(first.GetDraws(), 0);
    CHECK_EQ(first.GetScore(), 0.5);
    CHECK_EQ(first.GetScore(), repeated.GetScore());

    for (std::size_t i = 0; i < first.games.size(); ++i)
    {
        CHECK_EQ(first.games[i].seed.gameSeed, repeated.games[i].seed.gameSeed);
        CHECK_EQ(first.games[i].seed.searchSeed,
                 repeated.games[i].seed.searchSeed);
        CHECK_EQ(first.games[i].candidateSeat, repeated.games[i].candidateSeat);
        CHECK_EQ(first.games[i].outcome, repeated.games[i].outcome);
        CHECK_EQ(first.games[i].decisions, repeated.games[i].decisions);
    }
}

TEST_CASE("[Arena] - RejectsEmptySeedsInvalidLimitsAndUnfinishedGames")
{
    ArenaConfig config;
    config.searchLimits = { 2, 1 };
    config.maxDecisions = 1;

    UniformEvaluator candidate;
    UniformEvaluator incumbent;

    CHECK_THROWS_AS(RunArena(config, candidate, incumbent),
                    std::invalid_argument);

    config.seeds = { { 1082, 42 } };

    CHECK_THROWS_AS(RunArena(config, candidate, incumbent), std::runtime_error);

    auto invalid = config;
    invalid.matchup.player2DeckID = "missing";

    CHECK_THROWS_AS(RunArena(invalid, candidate, incumbent),
                    std::invalid_argument);

    invalid = config;
    invalid.startPlayer = PlayerType::INVALID;

    CHECK_THROWS_AS(RunArena(invalid, candidate, incumbent),
                    std::invalid_argument);

    invalid = config;
    invalid.searchLimits.maxSimulations = 1;

    CHECK_THROWS_AS(RunArena(invalid, candidate, incumbent),
                    std::invalid_argument);

    invalid = config;
    invalid.exploration = -1.0;

    CHECK_THROWS_AS(RunArena(invalid, candidate, incumbent),
                    std::invalid_argument);

    invalid = config;
    invalid.searchLimits.maxDepth = 0;

    CHECK_THROWS_AS(RunArena(invalid, candidate, incumbent),
                    std::invalid_argument);

    invalid = config;
    invalid.maxDecisions = 0;

    CHECK_THROWS_AS(RunArena(invalid, candidate, incumbent),
                    std::invalid_argument);
}

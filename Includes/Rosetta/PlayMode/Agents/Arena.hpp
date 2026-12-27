// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_PLAYMODE_ARENA_HPP
#define ROSETTASTONE_PLAYMODE_ARENA_HPP

#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>

namespace RosettaStone::PlayMode
{
struct ArenaSeed
{
    unsigned int gameSeed = 0;
    unsigned int searchSeed = 0;
};

//! Each seed pair runs twice with the same decks, starter and search budget.
//! Only the evaluators swap seats.
struct ArenaConfig
{
    std::vector<ArenaSeed> seeds;
    PlayerType startPlayer = PlayerType::PLAYER1;
    PUCTSearchLimits searchLimits{ 32, 8 };
    double exploration = 1.0;
    std::size_t maxDecisions = 512;
    DeckMatchup matchup;
    std::optional<MatchupSampling> matchupSampling;
};

struct ArenaGameResult
{
    ArenaSeed seed;
    PlayerType candidateSeat;
    //! Terminal outcome from the candidate's perspective.
    PlayState outcome;
    std::size_t decisions;
    EpisodeProvenance provenance;
};

struct ArenaResult
{
    ArenaConfig config;
    //! Seed order, with candidate PLAYER1 then PLAYER2 for each seed pair.
    std::vector<ArenaGameResult> games;

    std::size_t GetWins() const;
    std::size_t GetDraws() const;
    std::size_t GetLosses() const;
    //! (wins + 0.5 * draws) / games; zero for an empty result.
    double GetScore() const;
};

//! Runs paired-seat fixed-deck matches with no root noise or action sampling.
//! Each real actor uses its own evaluator throughout its information-set
//! search. UniformEvaluator uses this same path as model-backed evaluators.
//! Requires nonempty seeds and valid SelfPlayEpisode search/safety settings.
//! A safety cutoff throws runtime_error rather than counting as a draw;
//! evaluator errors propagate, and no partial arena result is returned.
//! Deterministic evaluators reproduce results under ReplayGame's same-build
//! limits. Execution is single-threaded and preserves the ambient game RNG.
ArenaResult RunArena(const ArenaConfig& config, BatchedEvaluator& candidate,
                     BatchedEvaluator& incumbent);
}  // namespace RosettaStone::PlayMode

#endif  // ROSETTASTONE_PLAYMODE_ARENA_HPP

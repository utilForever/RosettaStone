// Copyright (c) 2026 Chris Ohk

#include <Rosetta/PlayMode/Agents/Arena.hpp>

#include <algorithm>
#include <stdexcept>

namespace RosettaStone::PlayMode
{
std::size_t ArenaResult::GetWins() const
{
    return std::ranges::count(games, PlayState::WON, &ArenaGameResult::outcome);
}

std::size_t ArenaResult::GetDraws() const
{
    return std::ranges::count(games, PlayState::TIED,
                              &ArenaGameResult::outcome);
}

std::size_t ArenaResult::GetLosses() const
{
    return std::ranges::count(games, PlayState::LOST,
                              &ArenaGameResult::outcome);
}

double ArenaResult::GetScore() const
{
    return games.empty() ? 0.0 : (GetWins() + 0.5 * GetDraws()) / games.size();
}

ArenaResult RunArena(const ArenaConfig& config, BatchedEvaluator& candidate,
                     BatchedEvaluator& incumbent)
{
    if (config.seeds.empty())
    {
        throw std::invalid_argument("Arena requires at least one seed pair");
    }

    SelfPlayEpisodeConfig episodeConfig;
    episodeConfig.matchup = config.matchup;
    episodeConfig.matchupSampling = config.matchupSampling;
    episodeConfig.startPlayer = config.startPlayer;
    episodeConfig.searchLimits = config.searchLimits;
    episodeConfig.exploration = config.exploration;
    episodeConfig.maxDecisions = config.maxDecisions;
    episodeConfig.evaluation = true;

    ArenaResult result{ config, {}, {}, {} };

    for (const auto& seed : config.seeds)
    {
        episodeConfig.gameSeed = seed.gameSeed;
        episodeConfig.searchSeed = seed.searchSeed;

        for (const auto seat : { PlayerType::PLAYER1, PlayerType::PLAYER2 })
        {
            const bool first = seat == PlayerType::PLAYER1;

            if (config.incumbentPolicyOnly)
            {
                episodeConfig.policyOnlySeat =
                    first ? PlayerType::PLAYER2 : PlayerType::PLAYER1;
            }

            const auto episode =
                RunSelfPlayEpisode(episodeConfig, first ? candidate : incumbent,
                                   first ? incumbent : candidate);

            if (episode.truncated)
            {
                throw std::runtime_error("Arena game reached maxDecisions");
            }

            for (const auto& decision : episode.decisions)
            {
                auto& agent = decision.player == seat ? result.candidate
                                                      : result.incumbent;

                ++agent.decisions;
                agent.decisionSeconds += decision.latencySeconds;
            }

            result.games.push_back(
                { seed, seat, episode.outcomes[first ? 0 : 1],
                  episode.decisions.size(), episode.provenance });
        }

        ++episodeConfig.matchupIndex;
    }

    return result;
}
}  // namespace RosettaStone::PlayMode

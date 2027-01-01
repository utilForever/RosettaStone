// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_PLAYMODE_SELF_PLAY_EPISODE_HPP
#define ROSETTASTONE_PLAYMODE_SELF_PLAY_EPISODE_HPP

#include <Rosetta/PlayMode/Agents/InformationSetSearch.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlaySample.hpp>

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace RosettaStone::PlayMode
{
//! Supported manifest IDs belong to absolute seats, regardless of who starts.
struct DeckMatchup
{
    std::string player1DeckID = "fixed_deck_mirror_v1";
    std::string player2DeckID = "fixed_deck_mirror_v1";

    bool operator==(const DeckMatchup&) const = default;

    //! Validates both manifests and requires a common format and concrete
    //! starting seat. Both decks shuffle and keep every opening card.
    GameConfig MakeGameConfig(PlayerType startPlayer) const;
};

//! The Wild Mage MVP fixture: two copies of each of 15 deterministic cards.
//! Both seats shuffle the same deck and keep every opening card.
//! Initializes card data on first use.
//! Only PLAYER1 and PLAYER2 are accepted as the starting seat.
GameConfig FixedDeckMirrorConfig(PlayerType startPlayer);

//! Uniform ordered pairs from a nonempty, ordered set of supported decks.
struct MatchupSampling
{
    std::vector<std::string> deckIDs;
    std::uint32_t seed = 0;
    bool allowMirrors = true;

    void Validate() const;
    //! Random access by zero-based episode or arena pair, independent of play.
    DeckMatchup Sample(std::uint32_t index) const;
    nlohmann::json ToJson() const;
    static MatchupSampling FromJson(const nlohmann::json& settings);
};

struct EpisodeProvenance
{
    static constexpr std::uint32_t VERSION = 1;
    static constexpr std::uint32_t SUITE_VERSION = 2;

    DeckMatchup matchup;
    std::string player1Fingerprint;
    std::string player2Fingerprint;
    std::uint32_t gameSeed = 0;
    std::uint32_t searchSeed = 0;
    PlayerType startPlayer = PlayerType::PLAYER1;
    std::optional<MatchupSampling> sampling;
    std::uint32_t index = 0;
    //! Empty for standalone games and evaluation. Only v2 records a suite.
    std::string trainingSuite;

    nlohmann::json ToJson() const;
    //! Recomputes the sampled pair and both fingerprints before accepting it.
    static EpisodeProvenance FromJson(const nlohmann::json& value);
};

struct SelfPlayEpisodeConfig
{
    unsigned int gameSeed = 0;
    unsigned int searchSeed = 0;
    PlayerType startPlayer = PlayerType::PLAYER1;
    PUCTSearchLimits searchLimits{ 32, 8 };
    double exploration = 1.0;
    std::size_t maxDecisions = 512;
    //! Evaluation disables root noise and action sampling.
    bool evaluation = false;
    RootNoiseConfig rootNoise;
    //! Use this temperature for game turns 1..temperatureTurns, then zero.
    //! A turn can contain several decisions; zero turns disables sampling.
    double temperature = 1.0;
    std::size_t temperatureTurns = 30;
    DeckMatchup matchup;
    std::optional<MatchupSampling> matchupSampling;
    std::uint32_t matchupIndex = 0;
    std::string trainingSuite;
    //! Evaluation only. The selected seat plays its highest legal prior
    //! without search and records a one-hot target for that decision.
    //! INVALID keeps search enabled for both seats.
    PlayerType policyOnlySeat = PlayerType::INVALID;

    EpisodeProvenance ResolveProvenance() const;
};

//! The seat and policy index belong to the state before applying the action.
struct SelfPlayDecision
{
    PlayerType player;
    std::size_t actionIndex;
    SelfPlaySample sample;
    //! Evaluation latency from observing the state through action selection.
    double latencySeconds = 0.0;
};

struct SelfPlayEpisodeResult
{
    //! Absolute seats [PLAYER1, PLAYER2]. PLAYING on a safety cutoff.
    std::array<PlayState, 2> outcomes;
    bool truncated = false;
    //! One entry per applied decision, in order. On a cutoff, samples remain
    //! pending (NaN outcome) and cannot be serialized for training.
    std::vector<SelfPlayDecision> decisions;
    EpisodeProvenance provenance;
    //! Evaluation games are ineligible for training replay.
    bool evaluation = false;
};

//! Runs the configured matchup with fresh information-set PUCT per decision.
//! Search sees only the actor's remembered draws and public reveals/history.
//! Requires at least two simulations, positive depth and decision limits,
//! and finite nonnegative exploration/temperature. Self-play also validates
//! rootNoise; invalid settings throw invalid_argument.
//! Terminal samples use the saved actor's outcome, including zero for a draw.
//! Safety cutoffs are not adjudicated as draws. Errors propagate without a
//! partial result. Single-threaded; reproducible with a deterministic evaluator
//! under ReplayGame's same-build limits. Does not consume the ambient RNG.
SelfPlayEpisodeResult RunSelfPlayEpisode(const SelfPlayEpisodeConfig& config,
                                         BatchedEvaluator& evaluator);

//! Uses the real acting seat's evaluator for its entire search, including
//! simulated opponent turns. Both seats share the same limits and information
//! rules. Passing the same evaluator for both seats is ordinary self-play.
SelfPlayEpisodeResult RunSelfPlayEpisode(const SelfPlayEpisodeConfig& config,
                                         BatchedEvaluator& player1Evaluator,
                                         BatchedEvaluator& player2Evaluator);
}  // namespace RosettaStone::PlayMode

#endif  // ROSETTASTONE_PLAYMODE_SELF_PLAY_EPISODE_HPP

// Copyright (c) 2026 Chris Ohk

#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>

#include <Rosetta/PlayMode/Agents/SelfPlayDraws.hpp>
#include <Rosetta/PlayMode/Cards/Cards.hpp>
#include <Rosetta/PlayMode/Decks/DeckManifest.hpp>

#include <cmath>
#include <random>
#include <stdexcept>
#include <utility>

namespace RosettaStone::PlayMode
{
namespace
{
// At the first MAIN_ACTION each seat has drawn four cards. The second
// player's Coin occupies a hand slot without consuming a draw position.
struct SeatDraws
{
    static constexpr std::size_t COIN = START_DECK_SIZE;

    std::vector<std::size_t> hand{ 0, 1, 2, 3 };
    std::size_t drawn = hand.size();
    std::array<int, START_DECK_SIZE> remembered{};
    std::array<int, START_DECK_SIZE> revealed{};

    void ObserveHand(const Observation& observation)
    {
        for (std::size_t slot = 0; slot < hand.size(); ++slot)
        {
            const auto draw = hand[slot];
            const auto id = observation.hand[slot][ObservationSchema::CARD_ID];

            if (draw == COIN)
            {
                if (id != Cards::FindCardByID("GAME_005")->dbfID)
                {
                    throw std::invalid_argument("Expected the startup Coin");
                }

                continue;
            }

            if (remembered[draw] && remembered[draw] != id)
            {
                throw std::invalid_argument(
                    "Unsupported change to a remembered draw");
            }

            remembered[draw] = id;
        }
    }

    void Play(std::size_t index)
    {
        const auto slot =
            (index - PolicySchema::PLAY_CARD) /
            (PolicySchema::TARGET_SLOTS * PolicySchema::POSITION_SLOTS *
             PolicySchema::OPTION_SLOTS);
        const auto draw = hand.at(slot);

        if (draw != COIN)
        {
            revealed[draw] = remembered[draw];
        }

        hand.erase(hand.begin() + slot);
    }

    void StartTurn(const std::vector<int>& graveyard, std::size_t previousSize)
    {
        const bool burn =
            drawn < START_DECK_SIZE && hand.size() == MAX_HAND_SIZE;

        if (graveyard.size() != previousSize + burn)
        {
            throw std::invalid_argument(
                "Unexpected graveyard change at turn start");
        }

        if (drawn == START_DECK_SIZE)
        {
            return;  // Fatigue
        }

        if (burn)
        {
            revealed[drawn] = graveyard.back();
            remembered[drawn] = graveyard.back();
        }
        else
        {
            hand.push_back(drawn);
        }

        ++drawn;
    }
};
}  // namespace

GameConfig DeckMatchup::MakeGameConfig(PlayerType startPlayer) const
{
    if (startPlayer != PlayerType::PLAYER1 &&
        startPlayer != PlayerType::PLAYER2)
    {
        throw std::invalid_argument(
            "Self-play requires a concrete starting seat");
    }

    const auto& first = GetSupportedDeckManifest(player1DeckID);
    const auto& second = GetSupportedDeckManifest(player2DeckID);

    first.Validate();
    second.Validate();

    if (first.deck.GetFormatType() != second.deck.GetFormatType())
    {
        throw std::invalid_argument("Matchup decks must share a format");
    }

    GameConfig config;
    config.formatType = first.deck.GetFormatType();
    config.startPlayer = startPlayer;
    config.player1Class = first.deck.GetClass();
    config.player2Class = second.deck.GetClass();
    config.skipMulligan = true;
    config.doShuffle = true;
    config.doFillDecks = false;
    config.player1Deck = GameConfig::MakeStartingDeck(first.deck);
    config.player2Deck = GameConfig::MakeStartingDeck(second.deck);

    return config;
}

GameConfig FixedDeckMirrorConfig(PlayerType startPlayer)
{
    return DeckMatchup{}.MakeGameConfig(startPlayer);
}

SelfPlayEpisodeResult RunSelfPlayEpisode(const SelfPlayEpisodeConfig& config,
                                         BatchedEvaluator& evaluator)
{
    return RunSelfPlayEpisode(config, evaluator, evaluator);
}

SelfPlayEpisodeResult RunSelfPlayEpisode(const SelfPlayEpisodeConfig& config,
                                         BatchedEvaluator& player1Evaluator,
                                         BatchedEvaluator& player2Evaluator)
{
    if (config.searchLimits.maxSimulations < 2 ||
        config.searchLimits.maxDepth == 0 || config.maxDecisions == 0 ||
        !std::isfinite(config.exploration) || config.exploration < 0.0 ||
        !std::isfinite(config.temperature) || config.temperature < 0.0)
    {
        throw std::invalid_argument(
            "Invalid self-play search or safety limits");
    }

    FixedDeckInformationSet information;
    information.config = config.matchup.MakeGameConfig(config.startPlayer);
    information.turnStartDrawsOnly = true;

    ReplayGame game(information.config, config.gameSeed);
    Random::engine_type searchSeeds(config.searchSeed);
    std::seed_seq actionSeed{ config.searchSeed, 1u };
    Random::engine_type actionRandom(actionSeed);
    SelfPlayEpisodeResult result;

    std::array<SeatDraws, 2> draws;
    const auto first = config.startPlayer == PlayerType::PLAYER1 ? 0 : 1;

    draws[1 - first].hand.push_back(SeatDraws::COIN);

    const auto* starter = game.GetCurrentPlayer();
    const auto opening = static_cast<int>(draws[first].drawn);

    CheckSelfPlayCounts(*starter, opening, START_DECK_SIZE - opening);
    CheckSelfPlayCounts(*starter->opponent, opening + 1,
                        START_DECK_SIZE - opening);

    while (game.GetOutcome(PlayerType::PLAYER1) == PlayState::PLAYING &&
           result.decisions.size() < config.maxDecisions)
    {
        information.actingPlayer = game.GetCurrentPlayer()->playerType;
        information.observation = EncodeObservation(game.GetGame());

        const auto seat =
            information.actingPlayer == PlayerType::PLAYER1 ? 0 : 1;

        draws[seat].ObserveHand(information.observation);
        information.knownDraws[seat] = draws[seat].remembered;
        information.knownDraws[1 - seat] = draws[1 - seat].revealed;

        const PolicyActions policy(game.GetGame());
        auto& evaluator = seat == 0 ? player1Evaluator : player2Evaluator;
        const auto search = SearchInformationSet(
            information, evaluator, config.searchLimits,
            static_cast<unsigned int>(searchSeeds()), config.exploration,
            config.evaluation ? std::nullopt
                              : std::make_optional(config.rootNoise));

        const auto turn = static_cast<std::size_t>(
            information.observation.turn[ObservationSchema::TURN_NUMBER]);
        const double temperature =
            !config.evaluation && turn <= config.temperatureTurns
                ? config.temperature
                : 0.0;
        const auto index =
            search.SampleRootAction(temperature, actionRandom).value();
        const auto action = policy.Decode(index);
        SelfPlaySample sample{
            FlattenObservation(information.observation), policy.GetLegalMask(),
            NormalizeVisitCounts(policy.GetLegalMask(), search.actions)
        };

        ApplySelfPlayAction(game, action, information.observation);
        result.decisions.push_back({ information.actingPlayer, index, sample });

        if (game.GetOutcome(PlayerType::PLAYER1) != PlayState::PLAYING)
        {
            break;
        }

        auto publicAction = EncodePublicAction(game.GetGame(), index);

        if (action.type == PlayerActionType::PLAY_CARD)
        {
            draws[seat].Play(index);
        }
        else if (action.type == PlayerActionType::END_TURN)
        {
            const auto next = 1 - seat;
            const auto previous =
                information.history.empty()
                    ? 0
                    : information.history.back().graveyardsAfter[next].size();

            draws[next].StartTurn(publicAction.graveyardsAfter[next], previous);
        }

        information.history.push_back(std::move(publicAction));
    }

    result.outcomes = { game.GetOutcome(PlayerType::PLAYER1),
                        game.GetOutcome(PlayerType::PLAYER2) };
    result.truncated = result.outcomes[0] == PlayState::PLAYING;

    if (!result.truncated)
    {
        for (auto& decision : result.decisions)
        {
            decision.sample.outcome = SelfPlayOutcome(game, decision.player);
        }
    }

    return result;
}
}  // namespace RosettaStone::PlayMode

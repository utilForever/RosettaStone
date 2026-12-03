// Copyright (c) 2026 Chris Ohk

#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>

#include <Rosetta/PlayMode/Cards/Cards.hpp>
#include <Rosetta/PlayMode/Zones/DeckZone.hpp>

#include <cmath>
#include <random>
#include <stdexcept>
#include <utility>

namespace RosettaStone::PlayMode
{
GameConfig FixedDeckMirrorConfig(PlayerType startPlayer)
{
    if (startPlayer != PlayerType::PLAYER1 &&
        startPlayer != PlayerType::PLAYER2)
    {
        throw std::invalid_argument(
            "Self-play requires a concrete starting seat");
    }

    Cards::GetInstance();

    GameConfig config;
    config.formatType = FormatType::WILD;
    config.startPlayer = startPlayer;
    config.player1Class = CardClass::MAGE;
    config.player2Class = CardClass::MAGE;
    config.skipMulligan = true;
    config.doShuffle = true;
    config.doFillDecks = false;

    // No generated cards, extra draws, hand/deck changes or random effects.
    constexpr std::array ids{ "CS2_168", "CS2_171", "CS2_172", "CS2_120",
                              "CS2_173", "CS2_125", "CS2_118", "CS2_182",
                              "CS2_179", "CS2_119", "CS2_200", "CS2_201",
                              "CS2_131", "CS2_029", "CS2_032" };

    static_assert(ids.size() * 2 == START_DECK_SIZE);

    for (std::size_t i = 0; i < ids.size(); ++i)
    {
        auto* card = Cards::FindCardByID(ids[i]);
        config.player1Deck[2 * i] = card;
        config.player1Deck[2 * i + 1] = card;
    }

    config.player2Deck = config.player1Deck;
    return config;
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
    information.config = FixedDeckMirrorConfig(config.startPlayer);

    ReplayGame game(information.config, config.gameSeed);
    Random::engine_type searchSeeds(config.searchSeed);
    std::seed_seq actionSeed{ config.searchSeed, 1u };
    Random::engine_type actionRandom(actionSeed);
    SelfPlayEpisodeResult result;

    std::array<std::array<int, START_DECK_SIZE>, 2> privateDraws{};
    std::array<std::array<int, START_DECK_SIZE>, 2> publicDraws{};

    // At the first MAIN_ACTION each seat has drawn four deck cards. The
    // second seat also holds the Coin, which has no initial-deck draw index.
    std::array<std::vector<std::size_t>, 2> handDraws{
        std::vector<std::size_t>{ 0, 1, 2, 3 },
        std::vector<std::size_t>{ 0, 1, 2, 3 }
    };
    handDraws[config.startPlayer == PlayerType::PLAYER1 ? 1 : 0].push_back(
        START_DECK_SIZE);

    std::array<std::size_t, 2> drawn{ 4, 4 };

    while (game.GetOutcome(PlayerType::PLAYER1) == PlayState::PLAYING &&
           result.decisions.size() < config.maxDecisions)
    {
        information.actingPlayer = game.GetCurrentPlayer()->playerType;
        information.observation = EncodeObservation(game.GetGame());

        const auto seat =
            information.actingPlayer == PlayerType::PLAYER1 ? 0 : 1;

        for (std::size_t slot = 0; slot < handDraws[seat].size(); ++slot)
        {
            const auto draw = handDraws[seat][slot];

            if (draw < START_DECK_SIZE)
            {
                privateDraws[seat][draw] =
                    information.observation
                        .hand[slot][ObservationSchema::CARD_ID];
            }
        }

        information.knownDraws = publicDraws;

        for (std::size_t draw = 0; draw < START_DECK_SIZE; ++draw)
        {
            if (privateDraws[seat][draw])
            {
                information.knownDraws[seat][draw] = privateDraws[seat][draw];
            }
        }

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

        game.ApplyAction(action);
        result.decisions.push_back({ information.actingPlayer, index, sample });

        if (game.GetOutcome(PlayerType::PLAYER1) != PlayState::PLAYING)
        {
            break;
        }

        if (action.type == PlayerActionType::PLAY_CARD)
        {
            const auto slot =
                (index - PolicySchema::PLAY_CARD) /
                (PolicySchema::TARGET_SLOTS * PolicySchema::POSITION_SLOTS *
                 PolicySchema::OPTION_SLOTS);
            const auto draw = handDraws[seat].at(slot);

            if (draw < START_DECK_SIZE)
            {
                publicDraws[seat][draw] = privateDraws[seat][draw];
            }

            handDraws[seat].erase(handDraws[seat].begin() + slot);
        }

        auto publicAction = EncodePublicAction(game.GetGame(), index);

        if (action.type == PlayerActionType::END_TURN)
        {
            const auto* next = game.GetCurrentPlayer();
            const auto nextSeat =
                next->playerType == PlayerType::PLAYER1 ? 0 : 1;
            const auto count = static_cast<std::size_t>(
                START_DECK_SIZE - next->GetDeckZone()->GetCount());

            // The fixture draws only at turn start, at most one card. Deck
            // counts and burned cards are public; remaining identities are not.
            if (count > drawn[nextSeat])
            {
                const auto draw = drawn[nextSeat]++;

                if (handDraws[nextSeat].size() == MAX_HAND_SIZE)
                {
                    publicDraws[nextSeat][draw] =
                        publicAction.graveyardsAfter[nextSeat].back();
                }
                else
                {
                    handDraws[nextSeat].push_back(draw);
                }
            }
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

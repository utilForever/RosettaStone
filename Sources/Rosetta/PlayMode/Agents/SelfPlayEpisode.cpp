// Copyright (c) 2026 Chris Ohk

#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>

#include <Rosetta/PlayMode/Agents/SelfPlayDraws.hpp>
#include <Rosetta/PlayMode/Cards/Cards.hpp>
#include <Rosetta/PlayMode/Decks/DeckManifest.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <random>
#include <set>
#include <stdexcept>
#include <utility>

namespace RosettaStone::PlayMode
{
namespace
{
using Json = nlohmann::json;

std::uint32_t ReadUint32(const Json& object, const char* key)
{
    const auto& value = object.at(key);

    if (!value.is_number_integer() || value < 0 ||
        value.get<std::uint64_t>() > std::numeric_limits<std::uint32_t>::max())
    {
        throw std::invalid_argument(std::string(key) + " must be a uint32");
    }

    return value.get<std::uint32_t>();
}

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

void MatchupSampling::Validate() const
{
    if (deckIDs.empty() || (!allowMirrors && deckIDs.size() < 2))
    {
        throw std::invalid_argument("Too few decks for matchup sampling");
    }

    std::set<std::string_view> seen;
    const auto format =
        GetSupportedDeckManifest(deckIDs.front()).deck.GetFormatType();

    for (const auto& id : deckIDs)
    {
        const auto& manifest = GetSupportedDeckManifest(id);
        manifest.Validate();

        if (!seen.insert(id).second || manifest.deck.GetFormatType() != format)
        {
            throw std::invalid_argument(
                "Matchup sampling requires distinct deck IDs of one format");
        }
    }
}

DeckMatchup MatchupSampling::Sample(std::uint32_t index) const
{
    Validate();

    std::seed_seq sequence{ seed, index };
    std::mt19937 random(sequence);

    // Specify the bounded draw so different standard libraries agree.
    const auto draw = [&random](std::size_t count) {
        constexpr std::uint64_t range = std::uint64_t{ 1 } << 32;
        auto value = random();

        while (value >= range - range % count)
        {
            value = random();
        }

        return value % count;
    };

    const auto first = draw(deckIDs.size());
    auto second = draw(allowMirrors ? deckIDs.size() : deckIDs.size() - 1);

    if (!allowMirrors && second >= first)
    {
        ++second;
    }

    return { deckIDs[first], deckIDs[second] };
}

Json MatchupSampling::ToJson() const
{
    return { { "seed", seed },
             { "deck_ids", deckIDs },
             { "allow_mirrors", allowMirrors } };
}

MatchupSampling MatchupSampling::FromJson(const Json& settings)
{
    if (!settings.is_object() || settings.size() != 3 ||
        !settings.contains("seed") || !settings.contains("deck_ids") ||
        !settings["deck_ids"].is_array() ||
        !settings.contains("allow_mirrors") ||
        !settings["allow_mirrors"].is_boolean())
    {
        throw std::invalid_argument(
            "matchup_sampling requires seed, deck_ids and allow_mirrors");
    }

    MatchupSampling sampling;
    sampling.seed = ReadUint32(settings, "seed");
    sampling.allowMirrors = settings["allow_mirrors"].get<bool>();

    for (const auto& id : settings["deck_ids"])
    {
        if (!id.is_string())
        {
            throw std::invalid_argument("deck_ids must be strings");
        }

        sampling.deckIDs.push_back(id.get<std::string>());
    }

    sampling.Validate();
    return sampling;
}

EpisodeProvenance SelfPlayEpisodeConfig::ResolveProvenance() const
{
    if (evaluation && !trainingSuite.empty())
    {
        throw std::invalid_argument(
            "Evaluation cannot declare a training suite");
    }

    if (matchupSampling && matchup != DeckMatchup{})
    {
        throw std::invalid_argument(
            "Cannot combine fixed and sampled matchups");
    }

    const auto decks =
        matchupSampling ? matchupSampling->Sample(matchupIndex) : matchup;
    return { decks,
             GetSupportedDeckManifest(decks.player1DeckID).Fingerprint(),
             GetSupportedDeckManifest(decks.player2DeckID).Fingerprint(),
             gameSeed,
             searchSeed,
             startPlayer,
             matchupSampling,
             matchupSampling ? matchupIndex : 0,
             trainingSuite };
}

Json EpisodeProvenance::ToJson() const
{
    if (startPlayer != PlayerType::PLAYER1 &&
        startPlayer != PlayerType::PLAYER2)
    {
        throw std::invalid_argument("Invalid episode starting seat");
    }

    Json settings = nullptr;

    if (sampling)
    {
        settings = sampling->ToJson();
        settings["index"] = index;
    }

    Json record = {
        { "version", trainingSuite.empty() ? VERSION : SUITE_VERSION },
        { "game_seed", gameSeed },
        { "search_seed", searchSeed },
        { "start_player", startPlayer == PlayerType::PLAYER1 ? 1 : 2 },
        { "player1",
          { { "id", matchup.player1DeckID },
            { "fingerprint", player1Fingerprint } } },
        { "player2",
          { { "id", matchup.player2DeckID },
            { "fingerprint", player2Fingerprint } } },
        { "sampling", settings }
    };

    if (!trainingSuite.empty())
    {
        record["training_suite"] = trainingSuite;
    }

    return record;
}

EpisodeProvenance EpisodeProvenance::FromJson(const Json& value)
{
    try
    {
        const auto version = ReadUint32(value, "version");
        SelfPlayEpisodeConfig config;

        if (version == SUITE_VERSION)
        {
            config.trainingSuite =
                value.at("training_suite").get<std::string>();
        }
        else if (version != VERSION)
        {
            throw std::invalid_argument(
                "Unsupported episode provenance version");
        }

        config.gameSeed = ReadUint32(value, "game_seed");
        config.searchSeed = ReadUint32(value, "search_seed");
        config.startPlayer = ReadUint32(value, "start_player") == 1
                                 ? PlayerType::PLAYER1
                                 : PlayerType::PLAYER2;

        auto settings = value.at("sampling");

        if (settings.is_null())
        {
            config.matchup = {
                value.at("player1").at("id").get<std::string>(),
                value.at("player2").at("id").get<std::string>()
            };
        }
        else
        {
            config.matchupIndex = ReadUint32(settings, "index");
            settings.erase("index");
            config.matchupSampling = MatchupSampling::FromJson(settings);
        }

        const auto expected = config.ResolveProvenance();

        if (value != expected.ToJson())
        {
            throw std::invalid_argument("Inconsistent episode provenance");
        }

        return expected;
    }
    catch (const Json::exception&)
    {
        throw std::invalid_argument("Invalid episode provenance");
    }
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

    if (config.policyOnlySeat != PlayerType::INVALID &&
        (!config.evaluation || (config.policyOnlySeat != PlayerType::PLAYER1 &&
                                config.policyOnlySeat != PlayerType::PLAYER2)))
    {
        throw std::invalid_argument(
            "Policy-only play needs an evaluation seat");
    }

    SelfPlayEpisodeResult result;
    result.provenance = config.ResolveProvenance();
    result.evaluation = config.evaluation;

    FixedDeckInformationSet information;
    information.config =
        result.provenance.matchup.MakeGameConfig(config.startPlayer);
    information.turnStartDrawsOnly = true;

    ReplayGame game(information.config, config.gameSeed);
    Random::engine_type searchSeeds(config.searchSeed);
    std::seed_seq actionSeed{ config.searchSeed, 1u };
    Random::engine_type actionRandom(actionSeed);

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
        using Clock = std::chrono::steady_clock;

        const auto start =
            config.evaluation ? Clock::now() : Clock::time_point{};

        information.actingPlayer = game.GetCurrentPlayer()->playerType;
        information.observation = EncodeObservation(game.GetGame());

        const auto seat =
            information.actingPlayer == PlayerType::PLAYER1 ? 0 : 1;

        draws[seat].ObserveHand(information.observation);
        information.knownDraws[seat] = draws[seat].remembered;
        information.knownDraws[1 - seat] = draws[1 - seat].revealed;

        const PolicyActions policy(game.GetGame());
        auto& evaluator = seat == 0 ? player1Evaluator : player2Evaluator;
        // Keep the seed stream indexed by real decision even without search.
        const auto seed = static_cast<unsigned int>(searchSeeds());
        const bool policyOnly =
            information.actingPlayer == config.policyOnlySeat;

        InformationSetSearchResult search;
        std::size_t index;

        if (policyOnly)
        {
            const EvaluationInput input{ information.observation,
                                         policy.GetLegalMask() };
            const auto batch = evaluator.Evaluate({ &input, 1 });
            const auto& priors = batch.front().priors;

            index = std::ranges::max_element(priors) - priors.begin();
        }
        else
        {
            search = SearchInformationSet(
                information, evaluator, config.searchLimits, seed,
                config.exploration,
                config.evaluation ? std::nullopt
                                  : std::make_optional(config.rootNoise));

            const auto turn = static_cast<std::size_t>(
                information.observation.turn[ObservationSchema::TURN_NUMBER]);
            const double temperature =
                !config.evaluation && turn <= config.temperatureTurns
                    ? config.temperature
                    : 0.0;

            index = search.SampleRootAction(temperature, actionRandom).value();
        }

        const auto action = policy.Decode(index);
        const double latency =
            config.evaluation
                ? std::chrono::duration<double>(Clock::now() - start).count()
                : 0.0;

        SelfPlaySample sample{ FlattenObservation(information.observation),
                               policy.GetLegalMask() };

        if (policyOnly)
        {
            sample.policyTarget[index] = 1.0f;
        }
        else
        {
            sample.policyTarget =
                NormalizeVisitCounts(sample.legalMask, search.actions);
        }

        ApplySelfPlayAction(game, action, information.observation);
        result.decisions.push_back(
            { information.actingPlayer, index, sample, latency });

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

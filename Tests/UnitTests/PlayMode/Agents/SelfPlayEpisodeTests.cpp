// Copyright (c) 2026 Chris Ohk

#include "doctest_proxy.hpp"

#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>
#include <Rosetta/PlayMode/Cards/Cards.hpp>
#include <Rosetta/PlayMode/Decks/DeckManifest.hpp>
#include <Rosetta/PlayMode/Tasks/SimpleTasks/ChangeEntityTask.hpp>
#include <Rosetta/PlayMode/Tasks/SimpleTasks/DrawTask.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <utility>

using namespace RosettaStone;
using namespace PlayMode;

namespace
{
void CheckEpisode(const SelfPlayEpisodeConfig& config,
                  const SelfPlayEpisodeResult& episode)
{
    ReplayGame replay(config.matchup.MakeGameConfig(config.startPlayer),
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

void CheckRepeat(const SelfPlayEpisodeResult& episode,
                 const SelfPlayEpisodeResult& repeated)
{
    CHECK_FALSE(repeated.truncated);
    CHECK(episode.outcomes == repeated.outcomes);
    REQUIRE_EQ(episode.decisions.size(), repeated.decisions.size());

    for (std::size_t i = 0; i < episode.decisions.size(); ++i)
    {
        const auto& decision = episode.decisions[i];
        const auto& other = repeated.decisions[i];

        CHECK_EQ(decision.player, other.player);
        CHECK_EQ(decision.actionIndex, other.actionIndex);
        CHECK_EQ(decision.sample.Serialize(), other.sample.Serialize());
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

class RecordingEvaluator final : public BatchedEvaluator
{
 public:
    std::vector<Observation> observations;
    std::size_t preferredAction = PolicySchema::END_TURN;
    float endTurnWeight = 0.0f;
    std::map<std::size_t, float> extraPriors;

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

            result.priors[input.legalMask[preferredAction]
                              ? preferredAction
                              : PolicySchema::END_TURN] = 1.0f;
            result.priors[PolicySchema::END_TURN] += endTurnWeight;

            for (const auto& [index, weight] : extraPriors)
            {
                result.priors[index] = weight;
            }

            results.push_back(std::move(result));
        }

        return results;
    }
};

// Exclude the Coin and fresh draws. They cannot tell us whether the four
// opening cards seen by the runner leaked into the other seat's search.
void CheckPrivateOpeningDraws(const RecordingEvaluator& evaluator, int turn,
                              int playedCard)
{
    std::array<std::set<int>, 4> openingDraws;

    for (const auto& observation : evaluator.observations)
    {
        if (observation.turn[ObservationSchema::TURN_NUMBER] != turn)
        {
            continue;
        }

        CHECK_EQ(observation.board[ObservationSchema::SELF][0]
                                  [ObservationSchema::CARD_ID],
                 playedCard);

        for (std::size_t slot = 0; slot < openingDraws.size(); ++slot)
        {
            openingDraws[slot].insert(
                observation.hand[slot][ObservationSchema::CARD_ID]);
        }
    }

    for (const auto& candidates : openingDraws)
    {
        CHECK_GT(candidates.size(), 1);
    }
}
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

TEST_CASE("[SelfPlayEpisode] - IndexedMatchupSamplingIsIndependentOfPlay")
{
    const std::string mage = "fixed_deck_mirror_v1";
    const std::string warrior = "wild_warrior_minions_v1";
    const auto ambient = Random::engine();
    MatchupSampling sampling{ { mage, warrior }, 1132 };
    const std::array<DeckMatchup, 5> expected{ { { mage, warrior },
                                                 { mage, warrior },
                                                 { mage, mage },
                                                 { warrior, warrior },
                                                 { warrior, mage } } };

    for (std::uint32_t i = 0; i < expected.size(); ++i)
    {
        CHECK(sampling.Sample(i) == expected[i]);
    }

    CHECK(sampling.Sample(0) == expected.front());

    sampling.seed = 0;
    CHECK(sampling.Sample(0) != expected.front());

    sampling.allowMirrors = false;
    CHECK(sampling.Sample(0) == DeckMatchup{ mage, warrior });
    CHECK(sampling.Sample(1) == DeckMatchup{ warrior, mage });
    CHECK(Random::engine() == ambient);

    for (const auto& ids : std::vector<std::vector<std::string>>{
             {}, { mage }, { mage, mage }, { warrior, mage, "unknown" } })
    {
        sampling.deckIDs = ids;
        CHECK_THROWS_AS(sampling.Sample(0), std::invalid_argument);
    }
}

TEST_CASE("[SelfPlayEpisode] - RejectsInvalidSampledProvenance")
{
    SelfPlayEpisodeConfig config;
    config.matchupSampling =
        MatchupSampling{ { "fixed_deck_mirror_v1", "wild_warrior_minions_v1" },
                         1132 };

    auto record = config.ResolveProvenance().ToJson();

    SUBCASE("Unsupported provenance version")
    {
        record["version"] = EpisodeProvenance::SUITE_VERSION + 1;
    }
    SUBCASE("Missing game seed")
    {
        record.erase("game_seed");
    }
    SUBCASE("Negative search seed")
    {
        record["search_seed"] = -1;
    }
    SUBCASE("Sampling seed outside uint32")
    {
        record["sampling"]["seed"] = std::uint64_t{ 1 } << 32;
    }
    SUBCASE("Boolean index")
    {
        record["sampling"]["index"] = true;
    }
    SUBCASE("Non-boolean mirror setting")
    {
        record["sampling"]["allow_mirrors"] = 1;
    }
    SUBCASE("Non-string deck ID")
    {
        record["sampling"]["deck_ids"][0] = 42;
    }
    SUBCASE("Index selects a different pair")
    {
        record["sampling"]["index"] = 2;
    }
    SUBCASE("Stale deck fingerprint")
    {
        record["player2"]["fingerprint"] = record["player1"]["fingerprint"];
    }

    CHECK_THROWS_AS(EpisodeProvenance::FromJson(record), std::invalid_argument);
}

TEST_CASE("[SelfPlayEpisode] - RejectsConflictingMatchupSettings")
{
    SelfPlayEpisodeConfig config;
    config.matchup.player2DeckID = "wild_warrior_minions_v1";
    config.matchupSampling =
        MatchupSampling{ { "fixed_deck_mirror_v1" }, 1132 };

    CHECK_THROWS_WITH_AS(config.ResolveProvenance(),
                         "Cannot combine fixed and sampled matchups",
                         std::invalid_argument);
}

TEST_CASE("[SelfPlayEpisode] - DeterministicUniformEpisode")
{
    for (const auto starter : { PlayerType::PLAYER1, PlayerType::PLAYER2 })
    {
        SelfPlayEpisodeConfig config;
        config.evaluation = true;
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

        CheckRepeat(episode, repeated);
    }
}

TEST_CASE("[SelfPlayEpisode] - SupportedMatchupsPlayLegalReproducibleGames")
{
    SelfPlayEpisodeConfig config;
    config.gameSeed = 1130;
    config.searchSeed = 42;
    config.startPlayer = PlayerType::PLAYER2;
    config.searchLimits = { 2, 1 };

    PlayingEvaluator evaluator;

    for (const auto& first : GetSupportedDeckManifests())
    {
        for (const auto& second : GetSupportedDeckManifests())
        {
            CAPTURE(first.id);
            CAPTURE(second.id);

            config.matchup = { first.id, second.id };

            const auto game = config.matchup.MakeGameConfig(config.startPlayer);

            CHECK_EQ(game.startPlayer, config.startPlayer);
            CHECK_EQ(game.player1Class, first.deck.GetClass());
            CHECK_EQ(game.player2Class, second.deck.GetClass());
            CHECK(std::ranges::equal(game.player1Deck, first.deck.GetCards()));
            CHECK(std::ranges::equal(game.player2Deck, second.deck.GetCards()));

            const auto episode = RunSelfPlayEpisode(config, evaluator);

            REQUIRE_FALSE(episode.truncated);
            CheckEpisode(config, episode);
            CheckRepeat(episode, RunSelfPlayEpisode(config, evaluator));
        }
    }
}

TEST_CASE("[SelfPlayEpisode] - PlaysAndConsecutiveDecisionsKeepDrawKnowledge")
{
    SelfPlayEpisodeConfig config;
    config.evaluation = true;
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
    DeckMatchup matchup;

    SUBCASE("Mirror")
    {
        // Do nothing
    }
    SUBCASE("Asymmetric")
    {
        matchup.player2DeckID = "wild_warrior_minions_v1";
    }

    for (const auto starter : { PlayerType::PLAYER1, PlayerType::PLAYER2 })
    {
        SelfPlayEpisodeConfig config;
        config.matchup = matchup;
        config.evaluation = true;
        config.gameSeed = 1078;
        config.searchSeed = 42;
        config.startPlayer = starter;
        config.searchLimits = { 16, 1 };
        config.maxDecisions = 2;

        RecordingEvaluator player1;
        RecordingEvaluator player2;
        const auto episode = RunSelfPlayEpisode(config, player1, player2);

        REQUIRE(episode.truncated);
        REQUIRE_EQ(episode.decisions.size(), 2);

        for (const auto& decision : episode.decisions)
        {
            REQUIRE_EQ(decision.actionIndex, PolicySchema::END_TURN);
        }

        const auto& second = starter == PlayerType::PLAYER1 ? player2 : player1;
        CheckPrivateOpeningDraws(second, 3, 0);
    }
}

TEST_CASE("[SelfPlayEpisode] - PublicPlayRevealsOnlyThePlayedDraw")
{
    SelfPlayEpisodeConfig config;
    config.matchup.player2DeckID = "wild_warrior_minions_v1";
    config.evaluation = true;
    config.searchSeed = 42;
    config.searchLimits = { 16, 1 };
    config.maxDecisions = 4;

    RecordingEvaluator mage;
    RecordingEvaluator warrior;

    // The Warrior's fifth draw follows four opening cards and the Coin.
    warrior.preferredAction =
        PolicySchema::PLAY_CARD + 5 * PolicySchema::TARGET_SLOTS *
                                      PolicySchema::POSITION_SLOTS *
                                      PolicySchema::OPTION_SLOTS;

    // Find a playable fifth draw without assuming a library's shuffle order.
    const auto gameConfig = config.matchup.MakeGameConfig(config.startPlayer);

    for (; config.gameSeed < 128; ++config.gameSeed)
    {
        ReplayGame game(gameConfig, config.gameSeed);

        game.ApplyAction({});

        const PolicyActions policy(game.GetGame());

        if (policy.GetLegalMask()[warrior.preferredAction])
        {
            break;
        }
    }

    REQUIRE_LT(config.gameSeed, 128);

    const auto episode = RunSelfPlayEpisode(config, mage, warrior);

    REQUIRE_EQ(episode.decisions.size(), 4);
    REQUIRE_EQ(episode.decisions[1].actionIndex, warrior.preferredAction);
    REQUIRE_EQ(episode.decisions[2].actionIndex, PolicySchema::END_TURN);
    REQUIRE_EQ(episode.decisions[3].actionIndex, PolicySchema::END_TURN);
    REQUIRE_FALSE(warrior.observations.empty());

    const auto played =
        warrior.observations.front().hand[5][ObservationSchema::CARD_ID];

    REQUIRE_GT(played, 0);
    // Only the Mage's turn-three search can produce these turn-four leaves.
    CheckPrivateOpeningDraws(mage, 4, played);
}

TEST_CASE("[SelfPlayEpisode] - AsymmetricBurnsRemainPublicThroughFatigue")
{
    SelfPlayEpisodeConfig config;
    config.matchup.player2DeckID = "wild_warrior_minions_v1";
    config.evaluation = true;
    config.gameSeed = 1131;
    config.searchLimits = { 2, 1 };

    for (const auto starter : { PlayerType::PLAYER1, PlayerType::PLAYER2 })
    {
        config.startPlayer = starter;

        RecordingEvaluator evaluator;
        const auto episode = RunSelfPlayEpisode(config, evaluator);

        // Every subsequent search must reproduce all burns from both seats.
        REQUIRE_FALSE(episode.truncated);
        CheckEpisode(config, episode);

        const auto& last = evaluator.observations.back();

        for (const auto& player : last.players)
        {
            CHECK_EQ(player[ObservationSchema::HAND_COUNT], MAX_HAND_SIZE);
            CHECK_EQ(player[ObservationSchema::DECK_COUNT], 0);
            CHECK_GT(player[ObservationSchema::FATIGUE], 0);
        }
    }
}

TEST_CASE("[SelfPlayEpisode] - UnexpectedHandChangeFailsBeforeLeafEvaluation")
{
    SelfPlayEpisodeConfig config;
    config.matchup.player2DeckID = "wild_warrior_minions_v1";
    config.evaluation = true;
    config.maxDecisions = 2;

    RecordingEvaluator first;
    RecordingEvaluator second;

    // The Coin follows the nonstarter's four opening draws.
    second.preferredAction =
        PolicySchema::PLAY_CARD + 4 * PolicySchema::TARGET_SLOTS *
                                      PolicySchema::POSITION_SLOTS *
                                      PolicySchema::OPTION_SLOTS;

    std::shared_ptr<ITask> effect = std::make_shared<SimpleTasks::DrawTask>(1);

    SUBCASE("Coin is the only visited action")
    {
        config.searchLimits = { 2, 1 };
    }
    SUBCASE("Search visits the Coin but would select End Turn")
    {
        // One visit each. The higher prior breaks the tie for End Turn.
        config.searchLimits = { 3, 1 };
        second.endTurnWeight = 1.25f;

        SUBCASE("Extra draw")
        {
            // Do nothing
        }
        SUBCASE("Transform the remaining hand without changing its size")
        {
            effect = std::make_shared<SimpleTasks::ChangeEntityTask>(
                "CS2_231", EntityType::HAND);
        }
    }

    auto& tasks = Cards::FindCardByID("GAME_005")->power.GetPowerTask();
    tasks.push_back(effect);

    CHECK_THROWS_WITH_AS(RunSelfPlayEpisode(config, first, second),
                         "Unsupported self-play hand or deck change",
                         std::invalid_argument);

    tasks.pop_back();

    // The second evaluator may see the root and the End Turn leaf only.
    REQUIRE_EQ(second.observations.size(),
               config.searchLimits.maxSimulations - 1);

    for (const auto& observation : second.observations)
    {
        if (observation.turn[ObservationSchema::TURN_NUMBER] == 2)
        {
            CHECK_EQ(observation.players[ObservationSchema::SELF]
                                        [ObservationSchema::DECK_COUNT],
                     START_DECK_SIZE - 5);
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
    invalid.matchup.player1DeckID = "missing";

    CHECK_THROWS_AS(RunSelfPlayEpisode(invalid, evaluator),
                    std::invalid_argument);

    invalid = config;
    invalid.matchup.player2DeckID.clear();

    CHECK_THROWS_AS(RunSelfPlayEpisode(invalid, evaluator),
                    std::invalid_argument);

    invalid = config;
    invalid.searchLimits.maxDepth = 0;

    CHECK_THROWS_AS(RunSelfPlayEpisode(invalid, evaluator),
                    std::invalid_argument);

    invalid = config;
    invalid.maxDecisions = 0;

    CHECK_THROWS_AS(RunSelfPlayEpisode(invalid, evaluator),
                    std::invalid_argument);

    for (const double temperature :
         { -1.0, std::numeric_limits<double>::infinity(),
           std::numeric_limits<double>::quiet_NaN() })
    {
        invalid = config;
        invalid.temperature = temperature;

        CHECK_THROWS_AS(RunSelfPlayEpisode(invalid, evaluator),
                        std::invalid_argument);
    }

    for (const double alpha : { 0.0, 1e308 })
    {
        invalid = config;
        invalid.rootNoise.alpha = alpha;

        CHECK_THROWS_AS(RunSelfPlayEpisode(invalid, evaluator),
                        std::invalid_argument);
    }
}

TEST_CASE("[SelfPlayEpisode] - SeededExplorationEpisode")
{
    SelfPlayEpisodeConfig config;
    config.gameSeed = 1078;
    config.searchSeed = 42;
    config.searchLimits = { 3, 1 };
    config.temperatureTurns = 12;

    UniformEvaluator evaluator;
    const auto ambient = Random::engine();
    const auto episode = RunSelfPlayEpisode(config, evaluator);
    const auto repeated = RunSelfPlayEpisode(config, evaluator);

    REQUIRE_FALSE(episode.truncated);
    CheckRepeat(episode, repeated);
    CheckEpisode(config, episode);
    CHECK(std::ranges::any_of(episode.decisions, [](const auto& decision) {
        return std::ranges::count_if(
                   decision.sample.policyTarget,
                   [](float probability) { return probability > 0.0f; }) > 1;
    }));

    CHECK(Random::engine() == ambient);
}

TEST_CASE("[SelfPlayEpisode] - TemperatureChangesAfterTheConfiguredTurn")
{
    SelfPlayEpisodeConfig config;
    config.gameSeed = 1078;
    config.searchLimits = { 8, 1 };
    config.maxDecisions = 20;
    config.rootNoise.fraction = 0.0;
    config.temperatureTurns = 100;

    constexpr std::size_t lastWarmTurn = 4;
    UniformEvaluator evaluator;

    const auto turnOf = [](const auto& decision) {
        return static_cast<std::size_t>(
            decision.sample.observation[1 + ObservationSchema::TURN_NUMBER]);
    };
    // Uniform priors break equal visits toward the lowest policy index.
    const auto greedyAction = [](const auto& decision) {
        const auto& target = decision.sample.policyTarget;
        return static_cast<std::size_t>(std::ranges::max_element(target) -
                                        target.begin());
    };

    bool coveredBoundary = false;

    for (unsigned int seed = 0; seed < 64 && !coveredBoundary; ++seed)
    {
        config.searchSeed = seed;
        const auto warm = RunSelfPlayEpisode(config, evaluator);
        std::size_t warmDecisions = 0;
        bool lateSample = false;
        std::size_t coldIndex = 0;

        // Find a distinguishing sample without assuming a library's RNG
        // mapping.
        for (; coldIndex < warm.decisions.size(); ++coldIndex)
        {
            const auto& decision = warm.decisions[coldIndex];

            if (turnOf(decision) > lastWarmTurn)
            {
                break;
            }

            if (turnOf(decision) == lastWarmTurn)
            {
                ++warmDecisions;
                lateSample |= coldIndex + 1 > lastWarmTurn &&
                              decision.actionIndex != greedyAction(decision);
            }
        }

        if (warmDecisions < 2 || !lateSample ||
            coldIndex == warm.decisions.size() ||
            warm.decisions[coldIndex].actionIndex ==
                greedyAction(warm.decisions[coldIndex]))
        {
            continue;
        }

        auto scheduledConfig = config;
        scheduledConfig.temperatureTurns = lastWarmTurn;
        scheduledConfig.maxDecisions = coldIndex + 1;

        const auto scheduled = RunSelfPlayEpisode(scheduledConfig, evaluator);

        REQUIRE_EQ(scheduled.decisions.size(), coldIndex + 1);

        for (std::size_t i = 0; i <= coldIndex; ++i)
        {
            CHECK(scheduled.decisions[i].sample.observation ==
                  warm.decisions[i].sample.observation);
            CHECK(scheduled.decisions[i].sample.policyTarget ==
                  warm.decisions[i].sample.policyTarget);

            if (i < coldIndex)
            {
                CHECK_EQ(scheduled.decisions[i].actionIndex,
                         warm.decisions[i].actionIndex);
            }
        }

        const auto& cold = scheduled.decisions[coldIndex];

        CHECK_EQ(turnOf(cold), lastWarmTurn + 1);
        CHECK_EQ(cold.actionIndex, greedyAction(cold));
        CHECK_NE(cold.actionIndex, warm.decisions[coldIndex].actionIndex);

        coveredBoundary = true;
    }

    CHECK(coveredBoundary);
}

TEST_CASE("[SelfPlayEpisode] - GreedyPolicySelectsHighestLegalPrior")
{
    for (const auto starter : { PlayerType::PLAYER1, PlayerType::PLAYER2 })
    {
        SelfPlayEpisodeConfig config;
        config.startPlayer = starter;
        config.policyOnlySeat = starter;
        config.evaluation = true;
        config.maxDecisions = 1;

        // Find two legal plays without relying on a library's shuffle order.
        const auto gameConfig = config.matchup.MakeGameConfig(starter);
        std::vector<std::size_t> plays;

        for (; config.gameSeed < 128; ++config.gameSeed)
        {
            ReplayGame game(gameConfig, config.gameSeed);
            const PolicyActions policy(game.GetGame());

            plays.clear();

            for (auto i = PolicySchema::PLAY_CARD; i < PolicySchema::ATTACK;
                 ++i)
            {
                if (policy.GetLegalMask()[i])
                {
                    plays.push_back(i);
                }
            }

            if (plays.size() >= 2)
            {
                break;
            }
        }

        REQUIRE_LT(config.gameSeed, 128);

        for (const bool tie : { false, true })
        {
            RecordingEvaluator evaluator;
            evaluator.extraPriors = { { plays[0], tie ? 2.0f : 1.0f },
                                      { plays[1], 2.0f },
                                      { PolicySchema::ATTACK, 3.0f } };

            const auto episode = RunSelfPlayEpisode(config, evaluator);
            REQUIRE_EQ(episode.decisions.size(), 1);

            const auto& decision = episode.decisions.front();
            CHECK_EQ(decision.player, starter);
            CHECK_FALSE(decision.sample.legalMask[PolicySchema::ATTACK]);

            const auto expected = tie ? plays[0] : plays[1];
            CHECK_EQ(decision.actionIndex, expected);

            VisitPolicy target{};
            target[expected] = 1.0f;
            CHECK(decision.sample.policyTarget == target);
        }
    }
}

TEST_CASE("[SelfPlayEpisode] - EvaluationIgnoresExplorationControls")
{
    SelfPlayEpisodeConfig config;
    config.gameSeed = 1078;
    config.searchSeed = 42;
    config.searchLimits = { 8, 1 };
    config.maxDecisions = 8;
    config.evaluation = true;
    config.rootNoise = { 0.01, 1.0 };
    config.temperature = 100.0;

    UniformEvaluator evaluator;

    const auto evaluation = RunSelfPlayEpisode(config, evaluator);
    config.evaluation = false;
    config.rootNoise.fraction = 0.0;
    config.temperatureTurns = 0;

    const auto disabled = RunSelfPlayEpisode(config, evaluator);

    REQUIRE_EQ(evaluation.decisions.size(), disabled.decisions.size());

    for (std::size_t i = 0; i < evaluation.decisions.size(); ++i)
    {
        const auto& decision = evaluation.decisions[i];

        CHECK_EQ(decision.actionIndex, disabled.decisions[i].actionIndex);
        CHECK(decision.sample.policyTarget ==
              disabled.decisions[i].sample.policyTarget);
        CHECK_EQ(decision.sample.policyTarget[decision.actionIndex],
                 *std::ranges::max_element(decision.sample.policyTarget));
    }
}

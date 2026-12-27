// Copyright (c) 2026 Chris Ohk

#include <Rosetta/PlayMode/Agents/InformationSetSearch.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlayDraws.hpp>

#include <algorithm>
#include <cmath>
#include <random>
#include <stdexcept>
#include <utility>

namespace RosettaStone::PlayMode
{
namespace
{
struct ObservedStep
{
    PlayerType player;
    Observation observation;
    std::array<std::vector<int>, 2> graveyards;
    std::size_t action = PolicySchema::NUM_ACTIONS;
    int playedCard = 0;

    bool operator==(const ObservedStep&) const = default;
};

struct Decision
{
    PlayerType player;
    std::vector<ObservedStep> history;
    EvaluationInput input;
    double value;
    std::size_t visits = 0;
    std::vector<PUCTNode> actions;
};

void AddRootNoise(std::vector<PUCTNode>& actions, const RootNoiseConfig& config,
                  unsigned int seed)
{
    if (config.fraction == 0.0)
    {
        return;
    }

    if (actions.size() == 1)
    {
        actions.front().prior = 1.0;
        return;
    }

    std::seed_seq noiseSeed{ seed, 0u };
    Random::engine_type random(noiseSeed);
    const bool smallAlpha = config.alpha < 1.0;
    std::gamma_distribution<double> gamma(
        smallAlpha ? config.alpha + 1.0 : config.alpha, 1.0);
    std::exponential_distribution<double> exponential;
    std::vector<double> noise(actions.size());

    for (auto& weight : noise)
    {
        weight = std::log(gamma(random));

        // Gamma(alpha) = Gamma(alpha + 1) * U^(1 / alpha). Keep the
        // alpha-scaled logarithm so small alpha cannot underflow every draw.
        if (smallAlpha)
        {
            weight = config.alpha * weight - exponential(random);
        }
    }

    const auto maximum = *std::ranges::max_element(noise);
    double total = 0.0;

    for (auto& weight : noise)
    {
        weight =
            std::exp((weight - maximum) / (smallAlpha ? config.alpha : 1.0));
        total += weight;
    }

    if (!std::isfinite(total) || total <= 0.0)
    {
        throw std::runtime_error("Dirichlet noise cannot be normalized");
    }

    double priorTotal = 0.0;

    for (std::size_t i = 0; i < actions.size(); ++i)
    {
        actions[i].prior = (1.0 - config.fraction) * actions[i].prior +
                           config.fraction * (noise[i] / total);
        priorTotal += actions[i].prior;
    }

    for (auto& action : actions)
    {
        action.prior /= priorTotal;
    }
}

std::unique_ptr<Decision> Expand(PlayerType player,
                                 const std::vector<ObservedStep>& history,
                                 EvaluationInput input,
                                 BatchedEvaluator& evaluator)
{
    const auto result = evaluator.Evaluate({ &input, 1 }).front();
    auto decision = std::make_unique<Decision>();

    decision->player = player;
    decision->history = history;
    decision->input = std::move(input);
    decision->value = result.value;

    for (std::size_t index = 0; index < PolicySchema::NUM_ACTIONS; ++index)
    {
        if (decision->input.legalMask[index])
        {
            PUCTNode statistics;
            statistics.actionIndex = index;
            statistics.player = player;
            statistics.prior = result.priors[index];

            decision->actions.push_back(statistics);
        }
    }

    return decision;
}
}  // namespace

std::optional<std::size_t> InformationSetSearchResult::GetRootAction() const
{
    if (actions.empty())
    {
        return std::nullopt;
    }

    const auto best = std::ranges::max_element(
        actions, [](const auto& left, const auto& right) {
            if (left.visitCount != right.visitCount)
            {
                return left.visitCount < right.visitCount;
            }

            if (left.prior != right.prior)
            {
                return left.prior < right.prior;
            }

            return left.actionIndex > right.actionIndex;
        });

    return best->actionIndex;
}

std::optional<std::size_t> InformationSetSearchResult::SampleRootAction(
    double temperature, Random::engine_type& random) const
{
    if (!std::isfinite(temperature) || temperature < 0.0)
    {
        throw std::invalid_argument("Invalid root action temperature");
    }

    if (temperature == 0.0 || actions.empty())
    {
        return GetRootAction();
    }

    const auto maxVisits =
        std::ranges::max_element(actions, {}, &PUCTNode::visitCount)
            ->visitCount;

    if (maxVisits == 0)
    {
        throw std::invalid_argument("Root action sampling needs action visits");
    }

    std::vector<double> weights;
    weights.reserve(actions.size());

    for (const auto& action : actions)
    {
        // Scale by the maximum before exponentiation to avoid overflow.
        weights.push_back(
            action.visitCount == 0
                ? 0.0
                : std::exp(std::log(static_cast<double>(action.visitCount) /
                                    maxVisits) /
                           temperature));
    }

    std::discrete_distribution<std::size_t> distribution(weights.begin(),
                                                         weights.end());
    return actions[distribution(random)].actionIndex;
}

InformationSetSearchResult SearchInformationSet(
    const FixedDeckInformationSet& information, BatchedEvaluator& evaluator,
    PUCTSearchLimits limits, unsigned int seed, double exploration,
    std::optional<RootNoiseConfig> rootNoise)
{
    if (limits.maxSimulations == 0 || limits.maxDepth == 0 ||
        !std::isfinite(exploration) || exploration < 0.0)
    {
        throw std::invalid_argument(
            "Invalid PUCT search limits or exploration");
    }

    if (rootNoise &&
        (!std::isfinite(rootNoise->alpha) || rootNoise->alpha <= 0.0 ||
         rootNoise->alpha > RootNoiseConfig::MAX_ALPHA ||
         !std::isfinite(rootNoise->fraction) || rootNoise->fraction < 0.0 ||
         rootNoise->fraction > 1.0))
    {
        throw std::invalid_argument("Invalid root Dirichlet noise settings");
    }

    Random::engine_type seeds(seed);
    std::array<std::vector<std::unique_ptr<Decision>>, 2> trees;
    Decision* root = nullptr;

    for (std::size_t simulation = 0; simulation < limits.maxSimulations;
         ++simulation)
    {
        Random::engine_type sampling(seeds());

        auto game = SampleDeterminization(information, sampling);
        std::vector<Decision*> decisions;
        std::vector<PUCTNode*> actions;
        std::array<std::vector<ObservedStep>, 2> histories;
        PlayerType valuePlayer = information.actingPlayer;
        double value = 0.0;

        for (std::size_t depth = 0;; ++depth)
        {
            if (game->GetOutcome(information.actingPlayer) !=
                PlayState::PLAYING)
            {
                value = game->GetReward(information.actingPlayer);
                break;
            }

            const auto player = game->GetCurrentPlayer()->playerType;
            const PolicyActions policy(game->GetGame());
            EvaluationInput input{ EncodeObservation(game->GetGame()),
                                   policy.GetLegalMask() };
            const auto publicState =
                EncodePublicAction(game->GetGame(), PolicySchema::END_TURN);
            const std::size_t seat = player == PlayerType::PLAYER1 ? 0 : 1;

            // Each player's tree remembers only that player's private views.
            histories[seat].push_back(
                { player, input.observation, publicState.graveyardsAfter });
            histories[1 - seat].push_back({ player, publicState.publicAfter,
                                            publicState.graveyardsAfter });

            const auto matches = [&](const auto& decision) {
                return decision->history == histories[seat] &&
                       decision->input.legalMask == input.legalMask;
            };

            if (depth == 0 && root &&
                (root->player != player ||
                 root->input.observation != input.observation ||
                 root->input.legalMask != input.legalMask))
            {
                throw std::invalid_argument(
                    "Determinizations disagree on the root decision");
            }

            auto& tree = trees[seat];
            const auto found = std::ranges::find_if(tree, matches);
            const bool expanded = found == tree.end();
            Decision* decision;

            if (expanded)
            {
                tree.push_back(Expand(player, histories[seat], std::move(input),
                                      evaluator));
                decision = tree.back().get();
            }
            else
            {
                decision = found->get();
            }

            if (depth == 0)
            {
                root = decision;

                if (expanded && rootNoise)
                {
                    AddRootNoise(root->actions, *rootNoise, seed);
                }
            }

            decisions.push_back(decision);

            if (expanded || depth == limits.maxDepth)
            {
                valuePlayer = player;
                value = decision->value;
                break;
            }

            const auto best = std::ranges::max_element(
                decision->actions, [&](const auto& left, const auto& right) {
                    return left.GetSelectionScore(player, decision->visits,
                                                  exploration) <
                           right.GetSelectionScore(player, decision->visits,
                                                   exploration);
                });

            actions.push_back(&*best);

            const auto action = policy.Decode(best->actionIndex);
            const auto* card =
                action.type == PlayerActionType::PLAY_CARD
                    ? game->GetGame().entityList.at(action.sourceID)->card
                    : nullptr;
            const int playedCard = card && !card->IsSecret() ? card->dbfID : 0;

            for (auto& history : histories)
            {
                history.back().action = best->actionIndex;
                history.back().playedCard = playedCard;
            }

            if (information.turnStartDrawsOnly)
            {
                ApplySelfPlayAction(*game, action, decision->input.observation);
            }
            else
            {
                game->ApplyAction(action);
            }
        }

        for (auto* decision : decisions)
        {
            ++decision->visits;
        }

        for (auto* action : actions)
        {
            auto& statistics = *action;
            ++statistics.visitCount;
            statistics.totalValue +=
                statistics.player == valuePlayer ? value : -value;
        }
    }

    if (!root)
    {
        throw std::logic_error("Information-set search has no root decision");
    }

    InformationSetSearchResult result;
    result.visitCount = root->visits;
    result.actions = std::move(root->actions);

    return result;
}
}  // namespace RosettaStone::PlayMode

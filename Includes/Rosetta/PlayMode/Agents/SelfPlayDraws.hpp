// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_PLAYMODE_SELF_PLAY_DRAWS_HPP
#define ROSETTASTONE_PLAYMODE_SELF_PLAY_DRAWS_HPP

#include <Rosetta/PlayMode/Games/Observation.hpp>
#include <Rosetta/PlayMode/Games/ReplayGame.hpp>
#include <Rosetta/PlayMode/Zones/DeckZone.hpp>
#include <Rosetta/PlayMode/Zones/HandZone.hpp>

namespace RosettaStone::PlayMode
{
inline void CheckSelfPlayCounts(const Player& player, int hand, int deck)
{
    if (player.GetHandZone()->GetCount() != hand ||
        player.GetDeckZone()->GetCount() != deck)
    {
        throw std::invalid_argument(
            "Unsupported self-play hand or deck change");
    }
}

// Keep the pre-action perspective even when End Turn changes the actor.
inline void ApplySelfPlayAction(ReplayGame& game, const PlayerAction& action,
                                const Observation& before)
{
    using namespace ObservationSchema;

    const auto* actor = game.GetCurrentPlayer();
    const auto& self = before.players[SELF];
    const auto& opponent = before.players[OPPONENT];
    const bool play = action.type == PlayerActionType::PLAY_CARD;
    const int playedSlot =
        play ? game.GetGame().entityList.at(action.sourceID)->GetZonePosition()
             : self[HAND_COUNT];
    const bool draw =
        action.type == PlayerActionType::END_TURN && opponent[DECK_COUNT] > 0;

    game.ApplyAction(action);

    CheckSelfPlayCounts(*actor, self[HAND_COUNT] - play, self[DECK_COUNT]);
    CheckSelfPlayCounts(
        *actor->opponent,
        opponent[HAND_COUNT] + (draw && opponent[HAND_COUNT] < MAX_HAND_SIZE),
        opponent[DECK_COUNT] - draw);

    auto& hand = *actor->GetHandZone();

    for (int slot = 0; slot < hand.GetCount(); ++slot)
    {
        const int original = slot < playedSlot ? slot : slot + 1;
        const auto* entity = hand[slot];

        if (!entity || !entity->card ||
            entity->card->dbfID != before.hand[original][CARD_ID])
        {
            throw std::invalid_argument(
                "Unsupported self-play hand or deck change");
        }
    }
}
}  // namespace RosettaStone::PlayMode

#endif  // ROSETTASTONE_PLAYMODE_SELF_PLAY_DRAWS_HPP

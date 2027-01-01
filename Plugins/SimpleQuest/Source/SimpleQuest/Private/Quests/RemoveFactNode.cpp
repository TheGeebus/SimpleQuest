// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/RemoveFactNode.h"

#include "SimpleQuestLog.h"
#include "Subsystems/WorldStateSubsystem.h"

void URemoveFactNode::ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const
{
	// Intentionally skips Super - utility node, no Live or FQuestStartedEvent. Routes through the WorldState
	// subsystem's RemoveFact for each tag in Facts. WorldState handles the multi-perspective fact dispatch +
	// FWorldStateFactRemovedEvent broadcast on the configured BroadcastMode.
	WorkThenForward(Call, 1);
}

void URemoveFactNode::DoWork(const FQuestNodeCall& Call, const int32 Index) const
{
	UWorldStateSubsystem* WorldState = Call.GetWorldState();
	if (!WorldState) return;

	// All of them change before anyone hears about the first.
	const FScopedFactChanges Together(WorldState);
	for (const FGameplayTag& FactTag : Facts)
	{
		WorldState->RemoveFact(FactTag, BroadcastMode);
		UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("URemoveFactNode: removed fact '%s' (broadcastMode=%s)"),
			*FactTag.ToString(), *UEnum::GetValueAsString(BroadcastMode));
	}
}

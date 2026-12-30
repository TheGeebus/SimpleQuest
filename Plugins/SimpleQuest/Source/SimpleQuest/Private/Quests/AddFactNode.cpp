// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/AddFactNode.h"

#include "SimpleQuestLog.h"
#include "Subsystems/WorldStateSubsystem.h"

void UAddFactNode::ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag)
{
	// Intentionally skips Super - utility node, no Live or FQuestStartedEvent. Routes through the WorldState
	// subsystem's AddFact for each tag in Facts. WorldState handles the multi-perspective fact dispatch +
	// FWorldStateFactAddedEvent broadcast on the configured BroadcastMode.
	WorkThenForward(1);
}

void UAddFactNode::DoWork(const int32 Index)
{
	UWorldStateSubsystem* WorldState = CachedGameInstance.IsValid() ? CachedGameInstance->GetSubsystem<UWorldStateSubsystem>() : nullptr;
	if (!WorldState) return;

	// All of them change before anyone hears about the first.
	const FScopedFactChanges Together(WorldState);
	for (const FGameplayTag& FactTag : Facts)
	{
		WorldState->AddFact(FactTag, BroadcastMode);
		UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UAddFactNode: added fact '%s' (broadcastMode=%s)"),
			*FactTag.ToString(), *UEnum::GetValueAsString(BroadcastMode));
	}
}

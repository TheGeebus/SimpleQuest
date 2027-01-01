// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/ClearFactNode.h"

#include "SimpleQuestLog.h"
#include "Subsystems/WorldStateSubsystem.h"

void UClearFactNode::ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const
{
	// Intentionally skips Super - utility node, no Live or FQuestStartedEvent. Routes through the WorldState
	// subsystem's ClearFact, which hard-removes the entry regardless of ref-count and broadcasts the boundary
	// event by default. Distinct from Remove Fact (which decrements; only removes on 1→0).
	WorkThenForward(Call, 1);
}

void UClearFactNode::DoWork(const FQuestNodeCall& Call, const int32 Index) const
{
	UWorldStateSubsystem* WorldState = Call.GetWorldState();
	if (!WorldState) return;

	// All of them change before anyone hears about the first.
	const FScopedFactChanges Together(WorldState);
	for (const FGameplayTag& FactTag : Facts)
	{
		WorldState->ClearFact(FactTag, bSuppressBroadcast);
		UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UClearFactNode: cleared fact '%s' (suppressBroadcast=%s)"),
			*FactTag.ToString(), bSuppressBroadcast ? TEXT("true") : TEXT("false"));
	}
}

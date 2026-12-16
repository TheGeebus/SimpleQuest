// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/PrereqGateNode.h"

void UPrereqGateNode::ActivateInternal(FGameplayTag InContextualTag)
{
	// Intentionally skips Super - gate is a utility node and does not write Live or publish FQuestStartedEvent.
	// The prereq evaluation + deferral happens in Super::Activate; this method runs when prereqs are confirmed
	// satisfied (immediately at activation, or after deferred wake-up via the OnPrereq* handlers).

	ForwardPendingActivations();
}


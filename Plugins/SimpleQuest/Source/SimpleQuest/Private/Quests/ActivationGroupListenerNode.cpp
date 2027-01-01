// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/ActivationGroupListenerNode.h"

#include "Subsystems/QuestManagerSubsystem.h"


void UActivationGroupListenerNode::ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const
{
	// Intentionally skips Super - utility nodes do not publish FQuestStartedEvent. A group listener's work is done by
	// the quest manager, which listens for the group from OnRegisteredWithManager on (see
	// UQuestManagerSubsystem::OnActivationGroupTriggered); this override exists only to suppress the base class's
	// start report in case any path ever calls Activate on a Listener instance.
}

void UActivationGroupListenerNode::OnRegisteredWithManager(const FQuestNodeCall& Call) const
{
	// The call's quest manager listens for the group on its own bus on this node's behalf, and passes each activation on in
	// its own game.
	if (UQuestManagerSubsystem* Manager = Call.GetManager()) Manager->ListenForActivationGroup(this, GroupTag);
}

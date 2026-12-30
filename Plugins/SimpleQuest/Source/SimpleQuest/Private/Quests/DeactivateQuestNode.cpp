// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/DeactivateQuestNode.h"

#include "SimpleQuestLog.h"
#include "Events/QuestDeactivateRequestEvent.h"
#include "Subsystems/SignalSubsystem.h"

void UDeactivateQuestNode::ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag)
{
	// Intentionally skips Super - utility nodes do not write Active or publish FQuestStartedEvent. All teardown work
	// (lifecycle checks, fact removal, FQuestDeactivatedEvent multi-publish, the deactivation cascade) routes through
	// the manager's deactivate-request handler, so graph-driven and BP-callable deactivations stay one mechanism.
	WorkThenForward(TargetQuestTags.Num());
}

void UDeactivateQuestNode::DoWork(const int32 Index)
{
	USignalSubsystem* Signals = CachedGameInstance.IsValid() ? CachedGameInstance->GetSubsystem<USignalSubsystem>() : nullptr;
	if (!Signals) return;

	const FGameplayTag Tag = TargetQuestTags.GetByIndex(Index);
	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UDeactivateQuestNode: '%s' - publishing DeactivateRequest (source=Internal)"), *Tag.ToString());
	Signals->PublishMessage(Tag_Channel_QuestDeactivateRequest, FQuestDeactivateRequestEvent(Tag, EDeactivationSource::Internal));
}


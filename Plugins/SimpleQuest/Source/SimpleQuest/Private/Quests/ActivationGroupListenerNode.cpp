// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/ActivationGroupListenerNode.h"

#include "SimpleQuestLog.h"
#include "Events/QuestActivationGroupTriggeredEvent.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Subsystems/SignalSubsystem.h"


void UActivationGroupListenerNode::ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag)
{
	// Intentionally skips Super - utility nodes do not publish FQuestStartedEvent. Group listeners do their work
	// via OnRegisteredWithManager (instance-lifetime signal subscription) and OnGroupSignalReceived; this override
	// exists only to suppress the base class's OnNodeStarted dispatch in case any path ever calls Activate on a
	// Listener instance.
}

void UActivationGroupListenerNode::OnRegisteredWithManager(const FQuestNodeCall& Call)
{
	if (!GroupTag.IsValid()) return;

	UGameInstance* GI = Call.GetGame();
	if (!GI) return;

	USignalSubsystem* Signals = GI->GetSubsystem<USignalSubsystem>();
	if (!Signals) return;

	// Defensive - ResetTransientState should have wiped any stale handle from the prior PIE session, but if
	// ActivateQuestlineGraph runs twice without a session boundary in between we'd end up double-subscribed.
	if (SignalSubscriptionHandle.IsValid())
	{
		Signals->UnsubscribeMessage(GroupTag, SignalSubscriptionHandle);
		SignalSubscriptionHandle.Reset();
	}

	SignalSubscriptionHandle = Signals->SubscribeMessage<FQuestActivationGroupTriggeredEvent>(
		GroupTag, this, &UActivationGroupListenerNode::OnGroupSignalReceived);

	UE_LOG(LogSimpleQuestActivation, Verbose,
		TEXT("ActivationGroupListener subscribed to '%s'"), *GroupTag.ToString());
}

void UActivationGroupListenerNode::OnGroupSignalReceived(FGameplayTag Channel, const FQuestActivationGroupTriggeredEvent& Event)
{
	UQuestManagerSubsystem* Manager = CachedGameInstance.IsValid() ? CachedGameInstance->GetSubsystem<UQuestManagerSubsystem>() : nullptr;
	if (!Manager) return;

	// What the Listener leads to belongs to whatever activated the Setter, and goes by the moment that began. It gets what the Setter was
	// activated with: a group adds nothing to the chain, and passes the OriginatingEventID on, so a Quest that completes further down
	// recognizes the same gameplay event. SourceTag is only for information.
	FQuestToDo Item(EQuestToDoKind::UtilityWork, this, Event.Since != INDEX_NONE ? Event.Since : Manager->EndingsSoFar);
	Item.Context.IncomingParams = Event.ForwardParams;
	Item.Context.IncomingParams.OriginChain = Event.OriginChain;
	Item.Context.IncomingParams.OriginatingEventID = Event.OriginatingEventID;

	UE_LOG(LogSimpleQuestActivation, Verbose,
		TEXT("ActivationGroupListener '%s' received signal - source='%s' chain-depth=%d eventGuid=%s"),
		*Event.GroupTag.ToString(),
		*Event.SourceTag.ToString(),
		Event.OriginChain.Num(),
		*Event.OriginatingEventID.AuthoredNodeGuid.ToString(EGuidFormats::Short));

	Manager->ForwardFromGroup(Item);
}

void UActivationGroupListenerNode::ResetTransientState()
{
	Super::ResetTransientState();
	// SignalSubscriptionHandle pointed at the prior PIE session's SignalSubsystem (now destroyed). Drop it
	// defensively so OnRegisteredWithManager's "already-subscribed" guard doesn't skip the new session's
	// subscribe call.
	SignalSubscriptionHandle.Reset();
}

void UActivationGroupListenerNode::BeginDestroy()
{
	if (SignalSubscriptionHandle.IsValid())
	{
		if (UGameInstance* GI = CachedGameInstance.Get())
		{
			if (USignalSubsystem* Signals = GI->GetSubsystem<USignalSubsystem>())
			{
				Signals->UnsubscribeMessage(GroupTag, SignalSubscriptionHandle);
			}
		}
		SignalSubscriptionHandle.Reset();
	}
	Super::BeginDestroy();
}
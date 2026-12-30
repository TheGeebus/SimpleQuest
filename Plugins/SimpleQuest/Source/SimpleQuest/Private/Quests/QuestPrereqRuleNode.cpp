// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/QuestPrereqRuleNode.h"

#include "SimpleQuestLog.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Events/QuestResolutionRecordedEvent.h"
#include "Events/QuestEntryRecordedEvent.h"
#include "Quests/Types/PrereqLeafSubscription.h"


void UQuestPrereqRuleNode::ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag)
{
	// Intentionally skips Super - utility nodes do not publish FQuestStartedEvent. Rule monitors do their work
	// via OnRegisteredWithManager (instance-lifetime subscription); this override exists only to suppress the
	// base class's OnNodeStarted dispatch in case any path ever calls Activate on a Rule monitor.
}

FQuestPrereqStatus UQuestPrereqRuleNode::GetPrerequisiteStatus(const UWorldStateSubsystem* WorldState, const UQuestStateSubsystem* QuestState) const
{
	return Expression.EvaluateWithLeafStatus(WorldState, QuestState);
}

void UQuestPrereqRuleNode::OnRegisteredWithManager(const FQuestNodeCall& Call)
{
	if (!Call.GetGame()) return;

	// May already be satisfied at graph load (mid-session activation, save-load restore, or any leaf whose
	// fact is already asserted from a prior phase).
	TryPublishRule(Call);

	// Symmetric: Fact leaves get the Removed handler as well as the Added one. A rule is a standing claim about the
	// present, so a leaf fact going away has to re-open the question exactly as one arriving does - otherwise a
	// Leaf(Fact) rule never retracts and a NOT(Fact) rule never republishes. Path / Resolution / Entry leaves are
	// append-only and have no "removed" channel, so this degenerates to the monotonic behavior for those kinds.
	FPrereqLeafSubscription::SubscribeLeavesForReevaluation(
		Expression,
		this,
		&UQuestPrereqRuleNode::OnLeafFactAdded,
		&UQuestPrereqRuleNode::OnLeafFactRemoved,
		&UQuestPrereqRuleNode::OnLeafResolutionRecorded,
		&UQuestPrereqRuleNode::OnLeafEntryRecorded,
		SubscriptionHandles);
}

void UQuestPrereqRuleNode::ResetTransientState()
{
	Super::ResetTransientState();
	// SubscriptionHandles point at the prior PIE's SignalSubsystem (now destroyed). Drop them defensively
	// so OnRegisteredWithManager subscribes cleanly via the new session's SignalSubsystem.
	SubscriptionHandles.Reset();
}

void UQuestPrereqRuleNode::OnLeafFactAdded(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event)
{
	TryPublishRule(CallFromCachedGame());
}

void UQuestPrereqRuleNode::OnLeafFactRemoved(FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event)
{
	TryPublishRule(CallFromCachedGame());
}

void UQuestPrereqRuleNode::OnLeafResolutionRecorded(FGameplayTag Channel, const FQuestResolutionRecordedEvent& Event)
{
	TryPublishRule(CallFromCachedGame());
}

void UQuestPrereqRuleNode::OnLeafEntryRecorded(FGameplayTag Channel, const FQuestEntryRecordedEvent& Event)
{
	TryPublishRule(CallFromCachedGame());
}

void UQuestPrereqRuleNode::TryPublishRule(const FQuestNodeCall& Call)
{
	if (!Call.GetGame()) return;

	UWorldStateSubsystem* WorldState = Call.GetWorldState();
	UQuestStateSubsystem* StateSubsystem = Call.GetQuestState();
	if (!WorldState || !StateSubsystem) return;
	const bool bIsAlways = Expression.IsAlways();
	const bool bEval = bIsAlways || Expression.Evaluate(WorldState, StateSubsystem);
	const bool bCurrentlyPublished = WorldState->HasFact(GroupTag);

	if (bEval && !bCurrentlyPublished)
	{
		WorldState->AddFact(GroupTag);
		UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("QuestPrereqRule '%s' published (expression %s)"),
			*GroupTag.ToString(), bIsAlways ? TEXT("Always") : TEXT("satisfied"));
	}
	else if (!bEval && bCurrentlyPublished)
	{
		WorldState->RemoveFact(GroupTag);
		UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("QuestPrereqRule '%s' retracted (expression no longer satisfied)"),
			*GroupTag.ToString());
	}

	// Subscriptions stay live for the rule's lifetime: NOT expressions require re-evaluation whenever a leaf
	// transitions. For monotonic AND/OR expressions this is cheap: AddFact on a count-already-positive tag bumps
	// the count without re-broadcasting, and we don't enter the publish branch twice.
}


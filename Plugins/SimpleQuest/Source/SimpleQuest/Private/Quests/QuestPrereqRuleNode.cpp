// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/QuestPrereqRuleNode.h"

#include "SimpleQuestLog.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"


void UQuestPrereqRuleNode::ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const
{
	// Intentionally skips Super - utility nodes do not publish FQuestStartedEvent. Rule monitors do their work
	// from OnRegisteredWithManager on, for as long as the manager that registered them lives; this override exists
	// only to suppress the base class's start report in case any path ever calls Activate on a Rule monitor.
}

FQuestPrereqStatus UQuestPrereqRuleNode::GetPrerequisiteStatus(const UWorldStateSubsystem* WorldState, const UQuestStateSubsystem* QuestState) const
{
	return Expression.EvaluateWithLeafStatus(WorldState, QuestState);
}

void UQuestPrereqRuleNode::OnRegisteredWithManager(const FQuestNodeCall& Call) const
{
	if (!Call.GetGame()) return;

	// May already be satisfied at graph load (mid-session activation, save-load restore, or any leaf whose
	// fact is already asserted from a prior phase).
	TryPublishRule(Call);

	// The call's quest manager listens on its own bus on this rule's behalf, and calls TryPublishRule whenever something
	// Expression reads changes in its game. It hears a fact being removed as well as added. A rule is a standing claim about the
	// present, so a leaf fact going away has to re-open the question exactly as one arriving does - otherwise a Leaf(Fact) rule
	// never retracts and a NOT(Fact) rule never republishes. Path / Resolution / Entry leaves are append-only and have no
	// "removed" channel.
	if (UQuestManagerSubsystem* Manager = Call.GetManager()) Manager->ListenForRule(this, Expression);
}

void UQuestPrereqRuleNode::TryPublishRule(const FQuestNodeCall& Call) const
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

	// The manager goes on listening for the rule's lifetime: NOT expressions require re-evaluation whenever a leaf
	// transitions. For monotonic AND/OR expressions this is cheap: AddFact on a count-already-positive tag bumps
	// the count without re-broadcasting, and we don't enter the publish branch twice.
}

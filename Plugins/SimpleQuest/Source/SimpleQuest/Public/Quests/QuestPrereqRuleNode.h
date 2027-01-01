// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Quests/QuestNodeBase.h"
#include "QuestPrereqRuleNode.generated.h"


UCLASS()
class SIMPLEQUEST_API UQuestPrereqRuleNode : public UQuestNodeBase
{
	GENERATED_BODY()
	friend class FQuestlineGraphCompiler;

	/** Has the rule check again when something it reads changes in the manager's game. */
	friend class UQuestManagerSubsystem;

	/** Test-only: the step-gate tests write the compiled fields the compiler would, to build a rule in code. */
	friend class FQuestStepGateTestAccess;

public:
	virtual void ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const override;

	/**
	 * A rule's expression lives in its own Expression field, not in the base's PrerequisiteExpression - a rule is not
	 * gated BY a condition, it IS one, and nothing ever gates its activation. The base accessor would therefore report
	 * bIsAlways over an empty leaf array, which reads as "no condition" to every inspection surface and leaves the
	 * Prerequisite Examiner unable to tint the expression it just drew. Answer from the field the node actually uses.
	 */
	virtual FQuestPrereqStatus GetPrerequisiteStatus(const UWorldStateSubsystem* WorldState, const UQuestStateSubsystem* QuestState) const override;

protected:
	virtual void OnRegisteredWithManager(const FQuestNodeCall& Call) const override;

	/** A rule is a standing claim about the present; a snapshot just replaced the present wholesale, so re-check it. */
	virtual void OnQuestStateReplaced(const FQuestNodeCall& Call) const override { TryPublishRule(Call); }

private:
	/** The fact written to WorldState when Expression evaluates true. */
	UPROPERTY() FGameplayTag GroupTag;

	/** The compiled prereq expression tree. Publishes GroupTag when it evaluates true against WorldState. */
	UPROPERTY() FPrerequisiteExpression Expression;

	/**
	 * Writes GroupTag in the call's game if Expression is met there and takes it away if not. The quest manager of each game that
	 * registered this rule calls it when the questline is registered, and again whenever something Expression reads changes in
	 * that game.
	 */
	void TryPublishRule(const FQuestNodeCall& Call) const;
};

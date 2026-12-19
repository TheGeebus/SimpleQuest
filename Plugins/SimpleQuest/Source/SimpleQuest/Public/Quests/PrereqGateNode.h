// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Quests/QuestNodeBase.h"
#include "PrereqGateNode.generated.h"

/**
 * Utility node that gates an activation cascade on a prerequisite expression. On activation, Super::Activate evaluates
 * PrerequisiteExpression; if satisfied, ActivateInternal fires Forward immediately. If unsatisfied, DeferActivation
 * subscribes to leaf channels and ActivateInternal fires Forward the moment the expression flips true. Compiled from
 * UQuestlineNode_PrereqGate via FQuestlineGraphCompiler::CompileUtilityNodes.
 *
 * Subscribes symmetrically so NOT(Fact) leaves wake on fact removal too - Fact leaves are reversible state by nature,
 * while Path / Resolution / Entry / Outcome leaves are append-only by registry shape and inherit no-op symmetric
 * subscription (the removed-event channels simply never fire for them).
 */
UCLASS()
class SIMPLEQUEST_API UPrereqGateNode : public UQuestNodeBase
{
	GENERATED_BODY()

	friend class FQuestlineGraphCompiler;

protected:
	virtual void ActivateInternal(FGameplayTag InContextualTag) override;
	virtual bool UseSymmetricPrereqSubscription() const override { return true; }

	virtual bool QueuesActivations() const override { return true; }
};

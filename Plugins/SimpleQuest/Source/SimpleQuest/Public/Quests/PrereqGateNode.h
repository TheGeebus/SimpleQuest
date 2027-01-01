// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/Types/OriginatingEventID.h"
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
	friend class UQuestManagerSubsystem;

protected:
	/**
	 * Passes the activation on, once for each completion. The same completion can reach a gate twice: by waking it, when that
	 * completion meets the last of the gate's prerequisites, and by a wire into the gate. Each game keeps the last completion its gate
	 * passed on (FQuestToDoNodeState::HandledEvents), and the gate does nothing for that one again. An activation that no completion
	 * led to is always passed on.
	 */
	virtual void ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const override;
	virtual bool UseSymmetricPrereqSubscription() const override { return true; }
};
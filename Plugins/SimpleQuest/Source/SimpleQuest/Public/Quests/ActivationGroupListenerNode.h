// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Quests/QuestNodeBase.h"
#include "ActivationGroupListenerNode.generated.h"

/**
 * Runtime instance for the editor "Activation Group: Exit" node - the LISTENER half of a group portal pair.
 * The quest manager of each game that registers it listens on that game's bus for the GroupTag signal channel, on
 * this node's behalf, for the FQuestActivationGroupTriggeredEvent published by every UActivationGroupSetterNode
 * sharing the same group tag. On signal received, the manager puts the payload's ForwardParams + OriginChain on its
 * to-do list for this node, which fires BoundaryCompletionsOnForward + activates NextNodesOnForward downstream.
 *
 * The manager listens from registration on, regardless of the containing wrapper's Live state - the always-armed
 * semantic supports cross-graph signaling and listeners-inside-inactive-wrappers cleanly.
 *
 * Editor naming follows graph-flow direction (signal exiting the group portal into local graph); runtime
 * naming follows functional role (the group's signal is listened for on behalf of this class).
 */
UCLASS()
class SIMPLEQUEST_API UActivationGroupListenerNode : public UQuestNodeBase
{
	GENERATED_BODY()

	friend class FQuestlineGraphCompiler;

protected:
	UPROPERTY(EditDefaultsOnly)
	FGameplayTag GroupTag;

	virtual void ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const override;
	virtual void OnRegisteredWithManager(const FQuestNodeCall& Call) const override;
};

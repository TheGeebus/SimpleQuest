// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Quests/QuestNodeBase.h"
#include "SetBlockedNode.generated.h"

UCLASS()
class SIMPLEQUEST_API USetBlockedNode : public UQuestNodeBase
{
	GENERATED_BODY()

	friend class FQuestlineGraphCompiler;
	
protected:
	/** The quest node tags to block. */
	UPROPERTY(EditDefaultsOnly)
	FGameplayTagContainer TargetQuestTags;

	/**
	 * When true, ActivateInternal also publishes FQuestDeactivateRequestEvent for each target tag in addition to
	 * writing the Blocked WorldState fact. Default false: a target that is already running stays running, but it can't
	 * progress or complete until the block is cleared, and nothing can start it again meanwhile. Designers opt in to
	 * ending it outright. Mirrors the editor node's bAlsoDeactivateTargets UPROPERTY.
	 */
	UPROPERTY(EditDefaultsOnly)
	bool bAlsoDeactivateTargets = false;

	/** Also block every Step and Quest inside each target. Mirrors the editor node's bBlockInnerGraphs UPROPERTY. */
	UPROPERTY(EditDefaultsOnly)
	bool bBlockInnerGraphs = true;

	virtual void ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const override;
	virtual void DoWork(const FQuestNodeCall& Call, int32 Index) const override;
};

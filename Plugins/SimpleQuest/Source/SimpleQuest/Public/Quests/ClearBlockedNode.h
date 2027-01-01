// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Quests/QuestNodeBase.h"
#include "ClearBlockedNode.generated.h"

UCLASS()
class SIMPLEQUEST_API UClearBlockedNode : public UQuestNodeBase
{
	GENERATED_BODY()

	friend class FQuestlineGraphCompiler;
	
protected:
	/** The quest node tag to unblock. */
	UPROPERTY(EditDefaultsOnly)
	FGameplayTagContainer TargetQuestTags;

	/** Also unblock every Step and Quest inside each target. Mirrors the editor node's bUnblockInnerGraphs UPROPERTY. */
	UPROPERTY(EditDefaultsOnly)
	bool bUnblockInnerGraphs = true;

	virtual void ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const override;
	virtual void DoWork(const FQuestNodeCall& Call, int32 Index) const override;

public:
	FORCEINLINE const FGameplayTagContainer& GetTargetQuestTags() const { return TargetQuestTags; }
};

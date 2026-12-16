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

	virtual bool ForwardsImmediately() const override { return true; }
	virtual void ActivateInternal(FGameplayTag InContextualTag) override;

public:
	FORCEINLINE const FGameplayTagContainer& GetTargetQuestTags() const { return TargetQuestTags; }
};

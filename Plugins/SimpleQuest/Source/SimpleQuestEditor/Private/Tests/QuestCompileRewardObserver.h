// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Events/QuestRewardGrantedEvent.h"
#include "Objectives/CountingQuestObjective.h"
#include "Rewards/XPReward.h"
#include "QuestCompileRewardObserver.generated.h"

UCLASS()
class UQuestCompileRewardObserver : public UObject
{
	GENERATED_BODY()

public:
	FGuid ExpectedReward;
	int32 Grants = 0;

	void OnReward(FGameplayTag, const FQuestRewardGrantedEvent& Event)
	{
		if (Event.Grant.RewardGuid == ExpectedReward) ++Grants;
	}
};

UCLASS()
class UQuestCompileSolvedObjective : public UCountingQuestObjective
{
	GENERATED_BODY()

public:
	TArray<FGameplayTag> GetPossibleOutcomes() const override
	{
		return {FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"))};
	}
};

UCLASS()
class UQuestCompileUnmovableReward : public UXPReward
{
	GENERATED_BODY()

public:
	bool Rename(const TCHAR* NewName, UObject* NewOuter, ERenameFlags Flags) override
	{
		if (NewName && NewOuter && NewOuter != GetOuter() && !(Flags & REN_Test)) return false;
		return Super::Rename(NewName, NewOuter, Flags);
	}
};

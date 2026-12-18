// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Events/QuestRewardGrantedEvent.h"
#include "Objectives/CountingQuestObjective.h"
#include "Quests/Types/QuestRewardPayloads.h"
#include "Rewards/XPReward.h"
#include "Components/QuestRewardRecipientComponent.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "QuestCompileRewardObserver.generated.h"

UCLASS()
class UQuestCompileRewardObserver : public UObject
{
	GENERATED_BODY()

public:
	FGuid ExpectedReward;
	int32 Grants = 0;
	TArray<int32> Amounts;
	TFunction<void()> FirstGrant;
	UFUNCTION()
	void OnRecipientGrant(FQuestRewardContext Grant)
	{
		OnReward(Grant.RewardType, FQuestRewardGrantedEvent(Grant));
	}

	void OnReward(FGameplayTag, const FQuestRewardGrantedEvent& Event)
	{
		if (Event.Grant.RewardGuid != ExpectedReward) return;
		++Grants;
		if (const auto* Amount = Event.Grant.CustomData.GetPtr<FQuestRewardAmount>()) Amounts.Add(Amount->Amount);
		if (Grants == 1 && FirstGrant) FirstGrant();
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
class UQuestCompileVictoryObjective : public UCountingQuestObjective
{
	GENERATED_BODY()

public:
	TArray<FGameplayTag> GetPossibleOutcomes() const override
	{
		return {FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Victory"))};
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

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
class UQuestInventoryProbe : public UQuestRewardRecipientComponent
{
	GENERATED_BODY()
public:
	int32 Balance = 0;
	int32 Grants = 0;
	int32 Attempts = 0;
	int32 RejectAt = 0;
	TArray<EQuestGrantResult> Failures;
	TFunction<void()> AfterApply;
	TFunction<void()> AfterFailure;
	UFUNCTION()
	void Notify(FQuestRewardContext Grant) { ++Grants; }
	UFUNCTION()
	void Failed(FQuestRewardContext Grant, EQuestGrantResult Reason)
	{
		Failures.Add(Reason);
		if (AfterFailure) AfterFailure();
	}
	virtual bool ApplyQuestReward_Implementation(const FQuestRewardContext& Grant) override
	{
		if (++Attempts == RejectAt) return false;
		const auto* Amount = Grant.CustomData.GetPtr<FQuestRewardAmount>();
		if (!Amount) return false;
		Balance += Amount->Amount;
		if (AfterApply) AfterApply();
		return true;
	}
};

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
class UQuestUnroutableReward : public UXPReward
{
	GENERATED_BODY()
protected:
	virtual void TryGrantReward_Implementation(const FQuestRewardActivationContext& Incoming) override
	{
		DeliverReward({}, FInstancedStruct{});
	}
};

UCLASS()
class UQuestCompileNestedReward : public UXPReward
{
	GENERATED_BODY()
public:
	TFunction<void()> AfterEmission;
	void TryGrantReward_Implementation(const FQuestRewardActivationContext& Incoming) override
	{
		Amount = 7;
		Super::TryGrantReward_Implementation(Incoming);
		if (AfterEmission)
		{
			auto Callback = MoveTemp(AfterEmission);
			Callback();
		}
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

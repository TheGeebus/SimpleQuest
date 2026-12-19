// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Components/SimpleCoreObserverComponent.h"
#include "Quests/Types/QuestRewardContext.h"
#include "Signals/Types/SignalRoutingFlags.h"
#include "QuestRewardRecipientComponent.generated.h"

struct FQuestRewardGrantedEvent;

/**
 * Per-reward-type subscription settings — one entry per reward-type channel the component reacts to.
 */
USTRUCT(BlueprintType)
struct FRewardTypeSubscription
{
	GENERATED_BODY()

	/**
	 * How this reward-type channel is matched. Descendants (default) = hierarchical: SimpleQuest.Reward.Currency also
	 * catches Currency.Gold / Currency.Gems / … . ExactMatch = only grants published on this exact tag. Ancestors /
	 * Bidirectional are reserved — the Ancestors walk is a no-op until the bus's publish-side descendant-walk lands.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite)
	ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe;
};

/** A matching component observes accepted grants. Exactly one matching component must
 * opt in and implement ApplyQuestReward for a grant requiring acknowledgement. */
UCLASS(ClassGroup=(Custom), meta=(BlueprintSpawnableComponent))
class SIMPLEQUEST_API UQuestRewardRecipientComponent : public USimpleCoreObserverComponent
{
	GENERATED_BODY()

public:
	DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnRewardGranted, FQuestRewardContext, Grant);

	/** Compatibility notification on the addressed component after acceptance. */
	UPROPERTY(BlueprintAssignable, BlueprintCallable)
	FOnRewardGranted OnRewardGranted;

	/**
	 * Reward-type channels this actor reacts to, each with its own routing mode. A parent type on Descendants (the
	 * default for new entries) catches its whole subtree; ExactMatch narrows to the exact type. Keys are picked from
	 * the SimpleQuest.Reward namespace.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Reward", meta = (Categories = "SimpleQuest.Reward"))
	TMap<FGameplayTag, FRewardTypeSubscription> ReactsToRewardTypes;

	/** Implement ApplyQuestReward to accept required grants. Observers leave this unchecked. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="Reward")
	bool bAppliesRewards = false;

	/** Select the observers and potential handlers for this grant. */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "Reward")
	bool DoesRewardTargetMe(const FQuestRewardContext& Grant) const;

protected:
	void HandleRewardGranted(FGameplayTag Channel, const FQuestRewardGrantedEvent& Event);
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	/** Return true after applying the grant synchronously. Deduplicate external work by DeliveryId. */
	UFUNCTION(BlueprintNativeEvent, Category="Reward")
	bool ApplyQuestReward(const FQuestRewardContext& Grant);

private:
	friend class UQuestManagerSubsystem;
	TSet<FDelegateHandle> RewardSubscriptions;
	bool ListensTo(FGameplayTag Type) const;
};

// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/QuestRewardNode.h"

#include "Rewards/QuestRewardBase.h"
#include "Events/QuestRewardGrantedEvent.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "SimpleQuestLog.h"

TArray<FQuestRewardPreview> UQuestRewardNode::DescribeRewards(AActor* Viewer, FGameplayTag ResolvingQuestTag) const
{
	TArray<FQuestRewardPreview> Previews;
	for (const TObjectPtr<UQuestRewardBase>& Reward : Rewards)
	{
		if (Reward) Previews.Append(Reward->DispatchDescribeReward(Viewer, ResolvingQuestTag));
	}
	return Previews;
}

TArray<FQuestRewardPreview> UQuestRewardNode::ResolveAdvertisedFromManifest(
	const TMap<FName, FQuestReachableRewards>& Manifest,
	const TMap<FName, TObjectPtr<UQuestNodeBase>>& NodeMap,
	FName PathIdentity,
	AActor* Viewer,
	bool bIncludeAnyOutcome, FGameplayTag ResolvingQuestTag)
{
	// The requested path's reward keys, plus the any-outcome (NAME_None) bucket when merging. AddUnique dedupes a key
	// that sits in both buckets (a reward on Any Outcome AND the named path).
	TArray<FName> RewardKeys;
	if (const FQuestReachableRewards* PathBucket = Manifest.Find(PathIdentity))
	{
		RewardKeys = PathBucket->RewardNodeKeys;
	}
	if (!PathIdentity.IsNone() && bIncludeAnyOutcome)
	{
		if (const FQuestReachableRewards* AnyBucket = Manifest.Find(NAME_None))
		{
			for (const FName& Key : AnyBucket->RewardNodeKeys) RewardKeys.AddUnique(Key);
		}
	}

	TArray<FQuestRewardPreview> Previews;
	for (const FName& Key : RewardKeys)
	{
		if (const UQuestRewardNode* RewardNode = Cast<UQuestRewardNode>(NodeMap.FindRef(Key)))
		{
			Previews.Append(RewardNode->DescribeRewards(Viewer, ResolvingQuestTag));
		}
	}
	return Previews;
}

void UQuestRewardNode::GrantRewardSet(const TArray<TObjectPtr<UQuestRewardBase>>& Rewards, const FQuestRewardActivationContext& Incoming, USignalSubsystem* Signals)
{
	TryGrantRewardSet(Rewards, Incoming, Signals);
}

bool UQuestRewardNode::TryGrantRewardSet(const TArray<TObjectPtr<UQuestRewardBase>>& Rewards, const FQuestRewardActivationContext& Incoming, USignalSubsystem* Signals)
{
	if (!Signals)
	{
		UE_LOG(LogSimpleQuestActivation, Warning, TEXT("GrantRewardSet: no SignalSubsystem - %d reward(s) not published."), Rewards.Num());
		return false;
	}
	const UGameInstance* Instance = Signals->GetGameInstance();
	auto* Manager = Instance ? Instance->GetSubsystem<UQuestManagerSubsystem>() : nullptr;
	const FQuestStateChange Issuing(Manager);
	const auto* State = Instance ? Instance->GetSubsystem<UQuestStateSubsystem>() : nullptr;
	const uint64 Session = State ? State->GetSessionGeneration() : 0;
	const auto IsCurrent = [State, Session] { return !State || State->GetSessionGeneration() == Session; };

	const auto Attempts = Rewards;
	for (UQuestRewardBase* Reward : Attempts)
	{
		if (!IsCurrent()) return false;
		if (!IsValid(Reward)) continue;

		for (FQuestRewardContext& Grant : Reward->CollectGrants(Incoming))
		{
			if (!IsCurrent()) return false;
			// Modifiers run BEFORE the validity check and before lineage is stamped. Before the check so one test
			// covers both what the reward produced and what a modifier turned it into; before the stamp so provenance
			// is written last and a modifier cannot corrupt it.
			if (!Reward->ApplyModifiersForState(Grant, Incoming, State)) continue;
			if (!IsCurrent()) return false;

			Grant.Instigator         = Incoming.Instigator;
			Grant.OriginTag          = Incoming.OriginTag;
			Grant.OriginChain        = Incoming.OriginChain;
			Grant.OriginatingEventID = Incoming.OriginatingEventID;
			Grant.RewardGuid         = Reward->RewardGuid;   // pairs with the advertisement's stamp; see FQuestRewardContext
			if (!Grant.Recipient.IsValid()) Grant.Recipient = Incoming.Instigator;

			UE_LOG(LogSimpleQuestActivation, Log, TEXT("GrantRewardSet: granting '%s' (recipient: %s)"),
				*Grant.RewardType.ToString(), Grant.Recipient.IsValid() ? TEXT("targeted") : TEXT("broadcast / instigator"));

			if (Manager)
			{
				const auto Delivery = Manager->DeliverReward(UQuestManagerSubsystem::FRewardAuthority{}, Grant, Reward->bRequiresApplication);
				if (Delivery == EQuestGrantResult::Skipped) continue;
				if (Delivery != EQuestGrantResult::Notified && Delivery != EQuestGrantResult::Applied) return false;
				continue;
			}
			else if (Reward->bRequiresApplication) return false;
			else if (!Grant.RewardType.IsValid()) continue;
			if (!IsCurrent()) return false;
			Signals->PublishMessage(Grant.RewardType, FQuestRewardGrantedEvent(Grant));
		}
	}
	return IsCurrent();
}

void UQuestRewardNode::ActivateInternal(FGameplayTag InContextualTag)
{
	FQuestRewardActivationContext Incoming;
	static_cast<FQuestContextBase&>(Incoming) = PendingActivationContext.IncomingParams;
	Incoming.Provenance                       = PendingActivationContext.Provenance;
	Incoming.IncomingOutcomeTag               = PendingActivationContext.IncomingOutcomeTag;
	// A reward node is tagless, so the nearest thing carrying a resolution history is whatever cascaded into it - which is
	// what OriginTag already holds. Reached from something that records no resolution, the count stays zero and nothing gates.
	Incoming.ResolvingQuestTag                = Incoming.OriginTag;

	UGameInstance* GI = CachedGameInstance.Get();
	USignalSubsystem* Signals = GI ? GI->GetSubsystem<USignalSubsystem>() : nullptr;
	if (TryGrantRewardSet(Rewards, Incoming, Signals)) ForwardActivation();
}

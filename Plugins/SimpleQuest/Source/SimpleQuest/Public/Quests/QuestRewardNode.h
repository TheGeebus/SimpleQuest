// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/Types/QuestRewardPreview.h"
#include "QuestRewardNode.generated.h"

class UQuestRewardBase;
struct FQuestRewardContext;
struct FQuestRewardActivationContext;

/**
 * Utility node that grants one or more rewards when activated, then forwards activation. Holds an Instanced array of
 * self-configuring UQuestRewardBase adapters; on activation it dispatches each (TryGrantReward), finalizes every queued
 * grant with the activation lineage, and publishes it as an FQuestRewardGrantedEvent on the grant's RewardType channel.
 *
 * Tagless + fire-when-reached (no Live / Started / Completed) - grant-once across save is free because restore never
 * re-reaches a fire-and-forward node. Compiled from UQuestlineNode_Reward (standalone) and synthesized from an Outcome
 * node's inline rewards, both via FQuestlineGraphCompiler. QuestContentGuid is the only durable identity handle.
 */
UCLASS()
class SIMPLEQUEST_API UQuestRewardNode : public UQuestNodeBase
{
	GENERATED_BODY()

	friend class FQuestlineGraphCompiler;

	/**
	 * Reward-set compilation tests. Reaches in for the same reason the hold tests do: Rewards is protected because a
	 * compiled node's contents are the compiler's to write, not because they are secret.
	 */
	friend class FQuestRewardSetTestAccess;

public:
	/**
	 * Preview aggregation - ask every reward this node holds what it WOULD grant, without granting. Iterates the
	 * Instanced Rewards and dispatches DescribeReward on each, concatenating the results. Pure: no delivery, no event,
	 * no forward. Backs the manager's advertisement queries (UQuestManagerSubsystem::ResolveAdvertisedRewards).
	 */
	TArray<FQuestRewardPreview> DescribeRewards(AActor* Viewer, FGameplayTag ResolvingQuestTag) const;

	/**
	 * Source-agnostic advertised-rewards walk - the shared core of both the live query (manager: nodes from
	 * LoadedNodeInstances) and the cold query (asset: nodes from CompiledNodes). Given a completing node's manifest and
	 * the node map to resolve keys against, gathers the requested path's reward-node keys (plus the any-outcome bucket
	 * when merging), resolves each to a UQuestRewardNode, and aggregates DescribeReward. Pure: no grant, no event.
	 * PathIdentity NAME_None queries the any-outcome bucket; bIncludeAnyOutcome merges it into a named path.
	 *
	 * NodeMap is either of the two maps from node key to node: a questline asset's compiled nodes, or the manager's registered ones,
	 * which it holds as const. They are different types, so this takes the map's type as a template parameter.
	 */
	template <typename TNodeMap>
	static TArray<FQuestRewardPreview> ResolveAdvertisedFromManifest(
		const TMap<FName, FQuestReachableRewards>& Manifest,
		const TNodeMap& NodeMap,
		FName PathIdentity,
		AActor* Viewer,
		bool bIncludeAnyOutcome,
		FGameplayTag ResolvingQuestTag)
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

	/**
	 * What one reward grants: asks it, applies its modifiers, and stamps where each grant came from (Instigator / Origin*, with the
	 * recipient defaulting to the Instigator). Publishes nothing. The quest manager does that, for a reward node and a questline alike.
	 */
	static TArray<FQuestRewardContext> TakeGrants(UQuestRewardBase* Reward, const FQuestRewardActivationContext& Incoming);

protected:
	/** The rewards granted when this node activates, in order. Each computes + delivers independently. */
	UPROPERTY(Instanced)
	TArray<TObjectPtr<UQuestRewardBase>> Rewards;

	virtual void ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const override;
	virtual void DoWork(const FQuestNodeCall& Call, int32 Index) const override;
};
// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Delegates/Delegate.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameplayTagContainer.h"
#include "Quests/Types/PrerequisiteExpression.h"
#include "Subsystems/SignalSubsystem.h"
#include "Events/QuestEntryRecordedEvent.h"
#include "Events/QuestResolutionRecordedEvent.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Templates/Identity.h"
#include "Utilities/QuestTagComposer.h"

namespace FPrereqLeafSubscription
{
	/**
	 * Per-channel subscription handles. One named slot per event type so multiple leaf kinds keyed on the same
	 * channel - most commonly a Leaf_Resolution and a Leaf_Entry both referencing the same source quest tag -
	 * can each hold their own subscription without one overwriting the other. Slots not populated by a given
	 * leaf kind stay default-invalid and are skipped during cleanup. Replaces the prior FPrereqLeafHandlePair
	 * (Added + Removed) which conflated event types behind a generic "Added" name.
	 */
	struct FPrereqLeafHandles
	{
		FDelegateHandle FactAdded;       // Leaf
		FDelegateHandle FactRemoved;     // Leaf, when the subscriber also hears a fact being removed
		FDelegateHandle Resolution;      // Leaf_Resolution
		FDelegateHandle Entry;           // Leaf_Entry
	};

	/**
	 * Unsubscribes every populated slot in Handles and clears the map. Replaces the inline iterate-and-
	 * unsubscribe pattern at every consumer cleanup site so the per-slot IsValid guards stay consistent.
	 */
	inline void UnsubscribeAll(USignalSubsystem* Signals, TMap<FGameplayTag, FPrereqLeafHandles>& Handles)
	{
		if (Signals)
		{
			for (auto& Pair : Handles)
			{
				if (Pair.Value.FactAdded.IsValid())   Signals->UnsubscribeMessage(Pair.Key, Pair.Value.FactAdded);
				if (Pair.Value.FactRemoved.IsValid()) Signals->UnsubscribeMessage(Pair.Key, Pair.Value.FactRemoved);
				if (Pair.Value.Resolution.IsValid())  Signals->UnsubscribeMessage(Pair.Key, Pair.Value.Resolution);
				if (Pair.Value.Entry.IsValid())       Signals->UnsubscribeMessage(Pair.Key, Pair.Value.Entry);
			}
		}
		Handles.Reset();
	}

	namespace Detail
	{
		/**
		 * Internal: both public forms forward here. Iterates Expr's leaves, per-event-type dedupes per channel, calls the
		 * type-appropriate SubscribeMessage on Signals, and invokes StoreHandles per newly-subscribed channel.
		 *
		 * BoundTypes is empty for a subscriber whose handlers take the channel and the event. It is one type for a subscriber
		 * that binds a value: its handlers take that value as a third argument, and BoundValues is the value to hand them.
		 *
		 * A null FactRemovedHandler subscribes to facts being added only.
		 *
		 * Per-event-type dedupe: a channel can be hit once per event type (Fact / Resolution / Entry) within a
		 * single expression. Multiple leaves of the SAME type on the SAME channel collapse to one subscription:
		 * the handler re-evaluates the full expression on any event, which checks each leaf internally via the
		 * type-appropriate Has* call. Mixed types on the same channel each get their own subscription, stored in
		 * distinct slots on the per-channel FPrereqLeafHandles record.
		 */
		template<typename T, typename... BoundTypes>
		void SubscribeImpl(
			USignalSubsystem* Signals,
			const FPrerequisiteExpression& Expr,
			T* Subscriber,
			void (T::*FactAddedHandler)(FGameplayTag, const FWorldStateFactAddedEvent&, BoundTypes...),
			void (T::*FactRemovedHandler)(FGameplayTag, const FWorldStateFactRemovedEvent&, BoundTypes...),
			void (T::*ResolutionHandler)(FGameplayTag, const FQuestResolutionRecordedEvent&, BoundTypes...),
			void (T::*EntryHandler)(FGameplayTag, const FQuestEntryRecordedEvent&, BoundTypes...),
			TFunctionRef<void(FGameplayTag Channel, const FPrereqLeafHandles& Slot)> StoreHandles,
			TIdentity_T<BoundTypes>... BoundValues)
		{
			static_assert(sizeof...(BoundTypes) <= 1, "A subscription binds one value at most.");
			if (!Subscriber || !Signals) return;

			TArray<FPrereqLeafDescriptor> Leaves;
			Expr.CollectLeaves(Leaves);

			TSet<FGameplayTag> SubscribedFactChannels;
			TSet<FGameplayTag> SubscribedResolutionChannels;
			TSet<FGameplayTag> SubscribedEntryChannels;
			TSet<FGameplayTag> SubscribedOutcomeChannels;

			for (const FPrereqLeafDescriptor& Leaf : Leaves)
			{
				if (Leaf.Type == EPrerequisiteExpressionType::Leaf)
				{
					const FGameplayTag& Channel = Leaf.FactTag;
					if (!Channel.IsValid() || SubscribedFactChannels.Contains(Channel)) continue;

					FPrereqLeafHandles Slot;
					Slot.FactAdded = Signals->template SubscribeMessage<FWorldStateFactAddedEvent>(Channel, Subscriber, FactAddedHandler, BoundValues...);
					if (FactRemovedHandler)
					{
						Slot.FactRemoved = Signals->template SubscribeMessage<FWorldStateFactRemovedEvent>(Channel, Subscriber, FactRemovedHandler, BoundValues...);
					}
					StoreHandles(Channel, Slot);
					SubscribedFactChannels.Add(Channel);
				}
				else if (Leaf.Type == EPrerequisiteExpressionType::Leaf_Path && Leaf.bResettableRead)
				{
					// Resettable path leaf reads its per-run mirror fact, so it must wake on WorldState fact
					// add/remove - the mirror is written on resolution and CLEARED on replay reset, and the
					// resolution-registry event never fires on reset, so subscribing there would miss the re-gate.
					// The mirror channel is the same MakeNodePathFact tag the leaf carries; re-derive it from
					// (quest, path) via the composer. Joins the Fact-channel dedupe set since it IS a fact channel.
					const FGameplayTag Channel = FQuestTagComposer::ResolvePathFactTag(Leaf.LeafQuestTag, Leaf.LeafPathIdentity);
					if (!Channel.IsValid() || SubscribedFactChannels.Contains(Channel)) continue;

					FPrereqLeafHandles Slot;
					Slot.FactAdded = Signals->template SubscribeMessage<FWorldStateFactAddedEvent>(Channel, Subscriber, FactAddedHandler, BoundValues...);
					if (FactRemovedHandler)
					{
						Slot.FactRemoved = Signals->template SubscribeMessage<FWorldStateFactRemovedEvent>(Channel, Subscriber, FactRemovedHandler, BoundValues...);
					}
					StoreHandles(Channel, Slot);
					SubscribedFactChannels.Add(Channel);
				}
				else if (Leaf.Type == EPrerequisiteExpressionType::Leaf_Resolution
					  || Leaf.Type == EPrerequisiteExpressionType::Leaf_Path)
				{
					// Both leaf kinds subscribe to FQuestResolutionRecordedEvent on the source quest's tag. The
					// handler re-evaluates the whole expression on event fire, which checks each leaf via its
					// type-appropriate Has* query (HasResolvedWith for Leaf_Resolution, HasResolvedAtPath for
					// Leaf_Path). One subscription per channel suffices; the SubscribedResolutionChannels set
					// dedupes across both leaf types.
					const FGameplayTag& Channel = Leaf.LeafQuestTag;
					if (!Channel.IsValid() || SubscribedResolutionChannels.Contains(Channel)) continue;

					FPrereqLeafHandles Slot;
					Slot.Resolution = Signals->template SubscribeMessage<FQuestResolutionRecordedEvent>(Channel, Subscriber, ResolutionHandler, BoundValues...);
					StoreHandles(Channel, Slot);
					SubscribedResolutionChannels.Add(Channel);
				}
				else if (Leaf.Type == EPrerequisiteExpressionType::Leaf_Outcome)
				{
					// Context-free outcome leaf - channel IS the outcome tag (Phase 6a outcome-channel publish
					// target). Subscribe to FQuestResolutionRecordedEvent on that channel; bus's hierarchical
					// delivery covers descendant outcomes. Handler re-evaluates the whole expression, which checks
					// each leaf via HasAnyQuestResolvedWith (also hierarchy-aware via MatchesTag).
					const FGameplayTag& Channel = Leaf.LeafOutcomeTag;
					if (!Channel.IsValid() || SubscribedOutcomeChannels.Contains(Channel)) continue;

					FPrereqLeafHandles Slot;
					Slot.Resolution = Signals->template SubscribeMessage<FQuestResolutionRecordedEvent>(Channel, Subscriber, ResolutionHandler, BoundValues...);
					StoreHandles(Channel, Slot);
					SubscribedOutcomeChannels.Add(Channel);
				}
				else if (Leaf.Type == EPrerequisiteExpressionType::Leaf_Entry)
				{
					const FGameplayTag& Channel = Leaf.LeafQuestTag;
					if (!Channel.IsValid() || SubscribedEntryChannels.Contains(Channel)) continue;

					FPrereqLeafHandles Slot;
					Slot.Entry = Signals->template SubscribeMessage<FQuestEntryRecordedEvent>(Channel, Subscriber, EntryHandler, BoundValues...);
					StoreHandles(Channel, Slot);
					SubscribedEntryChannels.Add(Channel);
				}
			}
		}

		/** Merges NewSlot into Existing, preserving any handles already populated on Existing. Used by the public
		 *  forms' StoreHandles lambdas so a channel hit by multiple leaf types accumulates handles across calls. */
		inline void MergeSlot(FPrereqLeafHandles& Existing, const FPrereqLeafHandles& NewSlot)
		{
			if (NewSlot.FactAdded.IsValid())   Existing.FactAdded   = NewSlot.FactAdded;
			if (NewSlot.FactRemoved.IsValid()) Existing.FactRemoved = NewSlot.FactRemoved;
			if (NewSlot.Resolution.IsValid())  Existing.Resolution  = NewSlot.Resolution;
			if (NewSlot.Entry.IsValid())       Existing.Entry       = NewSlot.Entry;
		}
	}

	/**
	 * Subscribes Subscriber to everything Expr reads, so it can evaluate Expr again whenever any of it changes. It hears a fact
	 * being REMOVED as well as added: the fact going away is what meets NOT(fact), and what has to withdraw a met state when its
	 * fact goes. Resolution and Entry have no "removed" event (both registries are append-only). Finds the bus through
	 * Subscriber's world. Used by UQuestManagerSubsystem::RegisterEnablementWatch and DeferChainToNextNodes.
	 *
	 * Stores handles in a TMap<FGameplayTag, FPrereqLeafHandles> per channel.
	 */
	template<typename T>
	void SubscribeLeavesForReevaluation(
		const FPrerequisiteExpression& Expr,
		T* Subscriber,
		void (T::*FactAddedHandler)(FGameplayTag, const FWorldStateFactAddedEvent&),
		void (T::*FactRemovedHandler)(FGameplayTag, const FWorldStateFactRemovedEvent&),
		void (T::*ResolutionHandler)(FGameplayTag, const FQuestResolutionRecordedEvent&),
		void (T::*EntryHandler)(FGameplayTag, const FQuestEntryRecordedEvent&),
		TMap<FGameplayTag, FPrereqLeafHandles>& OutHandles)
	{
		const UWorld* World = Subscriber ? Subscriber->GetWorld() : nullptr;
		UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
		USignalSubsystem* Signals = GameInstance ? GameInstance->GetSubsystem<USignalSubsystem>() : nullptr;

		Detail::SubscribeImpl(Signals, Expr, Subscriber,
			FactAddedHandler, FactRemovedHandler, ResolutionHandler, EntryHandler,
			[&OutHandles](FGameplayTag Channel, const FPrereqLeafHandles& Slot)
			{
				Detail::MergeSlot(OutHandles.FindOrAdd(Channel), Slot);
			});
	}

	/**
	 * The same for a subscriber that listens on behalf of many things at once, as the quest manager does for every node that
	 * waits on a prerequisite. BoundValue says which of them this subscription is for, and the bus hands it back to each handler
	 * as a third argument. Subscribes on the bus it is given.
	 *
	 * A null FactRemovedHandler hears facts being added only, so it never hears a NOT(fact) become true when the fact is
	 * removed. UQuestManagerSubsystem::ListenForPrerequisite passes one for every node but a Prerequisite Gate.
	 */
	template<typename T, typename BoundType>
	void SubscribeLeavesForReevaluation(
		USignalSubsystem* Signals,
		const FPrerequisiteExpression& Expr,
		T* Subscriber,
		void (T::*FactAddedHandler)(FGameplayTag, const FWorldStateFactAddedEvent&, BoundType),
		void (T::*FactRemovedHandler)(FGameplayTag, const FWorldStateFactRemovedEvent&, BoundType),
		void (T::*ResolutionHandler)(FGameplayTag, const FQuestResolutionRecordedEvent&, BoundType),
		void (T::*EntryHandler)(FGameplayTag, const FQuestEntryRecordedEvent&, BoundType),
		TIdentity_T<BoundType> BoundValue,
		TMap<FGameplayTag, FPrereqLeafHandles>& OutHandles)
	{
		Detail::SubscribeImpl(Signals, Expr, Subscriber,
			FactAddedHandler, FactRemovedHandler, ResolutionHandler, EntryHandler,
			[&OutHandles](FGameplayTag Channel, const FPrereqLeafHandles& Slot)
			{
				Detail::MergeSlot(OutHandles.FindOrAdd(Channel), Slot);
			},
			BoundValue);
	}
}

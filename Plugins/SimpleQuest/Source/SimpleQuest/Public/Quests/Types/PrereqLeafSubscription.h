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
#include "Utilities/QuestTagComposer.h"

namespace FPrereqLeafSubscription
{
	/**
	 * Per-channel subscription handles. One named slot per event type so multiple leaf kinds keyed on the same
	 * channel — most commonly a Leaf_Resolution and a Leaf_Entry both referencing the same source quest tag —
	 * can each hold their own subscription without one overwriting the other. Slots not populated by a given
	 * leaf kind stay default-invalid and are skipped during cleanup. Replaces the prior FPrereqLeafHandlePair
	 * (Added + Removed) which conflated event types behind a generic "Added" name.
	 */
	struct FPrereqLeafHandles
	{
		FDelegateHandle FactAdded;       // Leaf, both overloads
		FDelegateHandle FactRemoved;     // Leaf, symmetric overload only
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
		 * Internal: both public overloads forward here. Resolves USignalSubsystem from Subscriber's world chain
		 * (Subscriber must be a UObject with a working GetWorld(); UQuestNodeBase satisfies this via its GetWorld
		 * override that routes through CachedGameInstance, UQuestManagerSubsystem satisfies it directly as a
		 * UGameInstanceSubsystem). Iterates Expr's leaves, per-event-type dedupes per channel, calls the type-
		 * appropriate SubscribeMessage on the resolved SignalSubsystem, invokes StoreHandles per newly-subscribed
		 * channel.
		 *
		 * Per-event-type dedupe: a channel can be hit once per event type (Fact / Resolution / Entry) within a
		 * single expression. Multiple leaves of the SAME type on the SAME channel collapse to one subscription:
		 * the handler re-evaluates the full expression on any event, which checks each leaf internally via the
		 * type-appropriate Has* call. Mixed types on the same channel each get their own subscription, stored in
		 * distinct slots on the per-channel FPrereqLeafHandles record.
		 */
		template<typename T, typename... PayloadTypes>
		void SubscribeImpl(
			const FPrerequisiteExpression& Expr,
			T* Subscriber,
			void (T::*FactAddedHandler)(FGameplayTag, const FWorldStateFactAddedEvent&, PayloadTypes...),
			void (T::*FactRemovedHandler)(FGameplayTag, const FWorldStateFactRemovedEvent&, PayloadTypes...),
			void (T::*ResolutionHandler)(FGameplayTag, const FQuestResolutionRecordedEvent&, PayloadTypes...),
			void (T::*EntryHandler)(FGameplayTag, const FQuestEntryRecordedEvent&, PayloadTypes...),
			TFunctionRef<void(FGameplayTag Channel, const FPrereqLeafHandles& Slot)> StoreHandles,
			PayloadTypes... Payload)
		{
			if (!Subscriber) return;
			const UWorld* World = Subscriber->GetWorld();
			UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
			USignalSubsystem* Signals = GameInstance ? GameInstance->GetSubsystem<USignalSubsystem>() : nullptr;
			if (!Signals) return;

			TArray<FPrereqLeafDescriptor> Leaves;
			Expr.CollectLeaves(Leaves);

			TSet<FGameplayTag> SubscribedFactChannels;
			TSet<FGameplayTag> SubscribedResolutionChannels;
			TSet<FGameplayTag> SubscribedEntryChannels;
			TSet<FGameplayTag> SubscribedOutcomeChannels;
			constexpr auto Routing = FSignalRoutingDefaults::HierarchicalSubscribe;

			for (const FPrereqLeafDescriptor& Leaf : Leaves)
			{
				if (Leaf.Type == EPrerequisiteExpressionType::Leaf)
				{
					const FGameplayTag& Channel = Leaf.FactTag;
					if (!Channel.IsValid() || SubscribedFactChannels.Contains(Channel)) continue;

					FPrereqLeafHandles Slot;
					Slot.FactAdded = Signals->template SubscribeMessage<FWorldStateFactAddedEvent>(Channel, Subscriber, FactAddedHandler, Routing, Payload...);
					if (FactRemovedHandler)
					{
						Slot.FactRemoved = Signals->template SubscribeMessage<FWorldStateFactRemovedEvent>(Channel, Subscriber, FactRemovedHandler, Routing, Payload...);
					}
					StoreHandles(Channel, Slot);
					SubscribedFactChannels.Add(Channel);
				}
				else if (Leaf.Type == EPrerequisiteExpressionType::Leaf_Path && Leaf.bResettableRead)
				{
					// Resettable path leaf reads its per-run mirror fact, so it must wake on WorldState fact
					// add/remove — the mirror is written on resolution and CLEARED on replay reset, and the
					// resolution-registry event never fires on reset, so subscribing there would miss the re-gate.
					// The mirror channel is the same MakeNodePathFact tag the leaf carries; re-derive it from
					// (quest, path) via the composer. Joins the Fact-channel dedupe set since it IS a fact channel.
					const FGameplayTag Channel = Leaf.FactTag;
					if (!Channel.IsValid() || SubscribedFactChannels.Contains(Channel)) continue;

					FPrereqLeafHandles Slot;
					Slot.FactAdded = Signals->template SubscribeMessage<FWorldStateFactAddedEvent>(Channel, Subscriber, FactAddedHandler, Routing, Payload...);
					if (FactRemovedHandler)
					{
						Slot.FactRemoved = Signals->template SubscribeMessage<FWorldStateFactRemovedEvent>(Channel, Subscriber, FactRemovedHandler, Routing, Payload...);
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
					Slot.Resolution = Signals->template SubscribeMessage<FQuestResolutionRecordedEvent>(Channel, Subscriber, ResolutionHandler, Routing, Payload...);
					StoreHandles(Channel, Slot);
					SubscribedResolutionChannels.Add(Channel);
				}
				else if (Leaf.Type == EPrerequisiteExpressionType::Leaf_Outcome)
				{
					// Context-free outcome leaf — channel IS the outcome tag (Phase 6a outcome-channel publish
					// target). Subscribe to FQuestResolutionRecordedEvent on that channel; bus's hierarchical
					// delivery covers descendant outcomes. Handler re-evaluates the whole expression, which checks
					// each leaf via HasAnyQuestResolvedWith (also hierarchy-aware via MatchesTag).
					const FGameplayTag& Channel = Leaf.LeafOutcomeTag;
					if (!Channel.IsValid() || SubscribedOutcomeChannels.Contains(Channel)) continue;

					FPrereqLeafHandles Slot;
					Slot.Resolution = Signals->template SubscribeMessage<FQuestResolutionRecordedEvent>(Channel, Subscriber, ResolutionHandler, Routing, Payload...);
					StoreHandles(Channel, Slot);
					SubscribedOutcomeChannels.Add(Channel);
				}
				else if (Leaf.Type == EPrerequisiteExpressionType::Leaf_Entry)
				{
					const FGameplayTag& Channel = Leaf.LeafQuestTag;
					if (!Channel.IsValid() || SubscribedEntryChannels.Contains(Channel)) continue;

					FPrereqLeafHandles Slot;
					Slot.Entry = Signals->template SubscribeMessage<FQuestEntryRecordedEvent>(Channel, Subscriber, EntryHandler, Routing, Payload...);
					StoreHandles(Channel, Slot);
					SubscribedEntryChannels.Add(Channel);
				}
			}
		}

		/** Merges NewSlot into Existing, preserving any handles already populated on Existing. Used by the public
		 *  overloads' StoreHandles lambdas so a channel hit by multiple leaf types accumulates handles across calls. */
		inline void MergeSlot(FPrereqLeafHandles& Existing, const FPrereqLeafHandles& NewSlot)
		{
			if (NewSlot.FactAdded.IsValid())   Existing.FactAdded   = NewSlot.FactAdded;
			if (NewSlot.FactRemoved.IsValid()) Existing.FactRemoved = NewSlot.FactRemoved;
			if (NewSlot.Resolution.IsValid())  Existing.Resolution  = NewSlot.Resolution;
			if (NewSlot.Entry.IsValid())       Existing.Entry       = NewSlot.Entry;
		}

		inline auto StoreIn(TMap<FGameplayTag, FPrereqLeafHandles>& OutHandles)
		{
			return [&OutHandles](FGameplayTag Channel, const FPrereqLeafHandles& Slot)
			{
				MergeSlot(OutHandles.FindOrAdd(Channel), Slot);
			};
		}
	}

	/**
	 * One-way overload: for sites where leaves only need re-evaluation on Added (no NOT-expression flips that
	 * would require symmetric Add/Remove subscription). Used by UQuestNodeBase::DeferActivation,
	 * UQuestPrereqRuleNode::Activate, and UQuestManagerSubsystem::DeferChainToNextNodes.
	 *
	 * Stores handles in a TMap<FGameplayTag, FPrereqLeafHandles> per channel. FactRemoved stays default-invalid.
	 */
	template<typename T>
	void SubscribeLeavesForReevaluation(
		const FPrerequisiteExpression& Expr,
		T* Subscriber,
		void (T::*FactAddedHandler)(FGameplayTag, const FWorldStateFactAddedEvent&),
		void (T::*ResolutionHandler)(FGameplayTag, const FQuestResolutionRecordedEvent&),
		void (T::*EntryHandler)(FGameplayTag, const FQuestEntryRecordedEvent&),
		TMap<FGameplayTag, FPrereqLeafHandles>& OutHandles)
	{
		using FactRemovedHandlerType = void (T::*)(FGameplayTag, const FWorldStateFactRemovedEvent&);
		Detail::SubscribeImpl(Expr, Subscriber,
			FactAddedHandler, static_cast<FactRemovedHandlerType>(nullptr), ResolutionHandler, EntryHandler,
			Detail::StoreIn(OutHandles));
	}

	/**
	 * Bidirectional overload: for sites where NOT-expressions can flip a satisfied Leaf back to unsatisfied when the
	 * underlying fact is removed. Currently only UQuestManagerSubsystem::RegisterEnablementWatch needs this
	 * (FQuestEnabledEvent / FQuestDisabledEvent bidirectional UI sync requires it).
	 *
	 * Stores handles in the same TMap<FGameplayTag, FPrereqLeafHandles> shape. FactRemoved is populated on Leaf
	 * channels; Resolution and Entry have no symmetric "removed" event (both registries are append-only).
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
		Detail::SubscribeImpl(Expr, Subscriber,
			FactAddedHandler, FactRemovedHandler, ResolutionHandler, EntryHandler,
			Detail::StoreIn(OutHandles));
	}

	// Keep the original overloads for explicitly selected listeners with inherited
	// handlers. Only bound subscriptions need payload deduction from member pointers
	// (including calls whose final argument is a braced initializer).
	template<typename T, typename... PayloadTypes>
		requires (sizeof...(PayloadTypes) > 0)
	void SubscribeLeavesForReevaluation(
		const FPrerequisiteExpression& Expr,
		T* Subscriber,
		void (T::*FactAddedHandler)(FGameplayTag, const FWorldStateFactAddedEvent&, PayloadTypes...),
		void (T::*ResolutionHandler)(FGameplayTag, const FQuestResolutionRecordedEvent&, PayloadTypes...),
		void (T::*EntryHandler)(FGameplayTag, const FQuestEntryRecordedEvent&, PayloadTypes...),
		TMap<FGameplayTag, FPrereqLeafHandles>& OutHandles,
		PayloadTypes... Payload)
	{
		using FactRemovedHandlerType = void (T::*)(FGameplayTag, const FWorldStateFactRemovedEvent&, PayloadTypes...);
		Detail::SubscribeImpl(Expr, Subscriber,
			FactAddedHandler, static_cast<FactRemovedHandlerType>(nullptr), ResolutionHandler, EntryHandler,
			Detail::StoreIn(OutHandles), Payload...);
	}

	template<typename T, typename... PayloadTypes>
		requires (sizeof...(PayloadTypes) > 0)
	void SubscribeLeavesForReevaluation(
		const FPrerequisiteExpression& Expr,
		T* Subscriber,
		void (T::*FactAddedHandler)(FGameplayTag, const FWorldStateFactAddedEvent&, PayloadTypes...),
		void (T::*FactRemovedHandler)(FGameplayTag, const FWorldStateFactRemovedEvent&, PayloadTypes...),
		void (T::*ResolutionHandler)(FGameplayTag, const FQuestResolutionRecordedEvent&, PayloadTypes...),
		void (T::*EntryHandler)(FGameplayTag, const FQuestEntryRecordedEvent&, PayloadTypes...),
		TMap<FGameplayTag, FPrereqLeafHandles>& OutHandles,
		PayloadTypes... Payload)
	{
		Detail::SubscribeImpl(Expr, Subscriber,
			FactAddedHandler, FactRemovedHandler, ResolutionHandler, EntryHandler,
			Detail::StoreIn(OutHandles), Payload...);
	}
}

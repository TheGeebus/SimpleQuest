// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Subsystems/QuestStateSubsystem.h"

#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameplayTagsManager.h"
#include "SimpleQuestLog.h"
#include "Events/QuestEntryRecordedEvent.h"
#include "Events/QuestlineStartRequestEvent.h"
#include "Events/QuestActivationGroupTriggeredEvent.h"
#include "Events/QuestTriggerFiredEvent.h"
#include "Events/QuestRewardGrantedEvent.h"
#include "Events/QuestResolutionRecordedEvent.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/Types/QuestDisplayDataRecord.h"
#include "Objectives/QuestObjective.h"
#include "Display/QuestDisplayData.h"
#include "Quests/Types/QuestRoleSourceInfo.h"
#include "Quests/Types/SimpleQuestSaveSnapshot.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Utilities/QuestLifecycleQuery.h"
#include "Utilities/QuestTagComposer.h"
#include "Subsystems/WorldStateSubsystem.h"


namespace
{
	/**
	 * State-side multichannel publish helper. Builds the channel set as canonical + each registered alias from
	 * the reverse-alias map and forwards to the bus's multichannel publish primitive. Treats the call
	 * as one event instance addressable under all channels - subscribers bound to any perspective receive once
	 * (default deduplication-on), with matched-channel attribution in the callback's first arg per the channels-route /
	 * payloads-decide contract. Event.QuestTag (set canonically by the caller's event constructor) stays invariant
	 * across deliveries; payload identity vs delivery metadata are kept distinct.
	 *
	 * Sibling pattern to FQuestPublish::OnAllNodeTags, but uses the state subsystem's tag-keyed alias map rather
	 * than per-node alias arrays - the state subsystem's events don't carry a node reference at this layer.
	 */
	template <typename EventType>
	void PublishWithAliases(USignalSubsystem* Signals, FGameplayTag CanonicalTag, const TMap<FGameplayTag, TArray<FGameplayTag>>& AliasReverseMap,
		EventType Event, TArrayView<const FGameplayTag> AdditionalChannels = {})
	{
		if (!Signals || !CanonicalTag.IsValid()) return;

		TArray<FGameplayTag> Channels;
		Channels.Add(CanonicalTag);
		if (const TArray<FGameplayTag>* Aliases = AliasReverseMap.Find(CanonicalTag))
		{
			for (const FGameplayTag& AliasTag : *Aliases)
			{
				if (AliasTag.IsValid()) Channels.Add(AliasTag);
			}
		}
		
		// Cross-cutting channels - for resolution / entry events these include the outcome tag (and incoming
		// outcome tag, respectively) so subscribers can bind by outcome semantically without filtering payloads
		// on a quest-tag-keyed subscription. Bus dedupe-on-by-default collapses delivery to one callback per
		// subscriber when they bind on multiple matched channels.
		for (const FGameplayTag& Extra : AdditionalChannels)
		{
			if (Extra.IsValid()) Channels.Add(Extra);
		}

		Signals->PublishMessageOnChannels(MoveTemp(Channels), Event);
	}
}

void UQuestStateSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	Collection.InitializeDependency<UWorldStateSubsystem>();
	Collection.InitializeDependency<USignalSubsystem>();
	if (auto* State = GetGameInstance()->GetSubsystem<UWorldStateSubsystem>())
		ProjectionKey = State->ReserveProjection(FQuestTagComposer::StateNamespace);
	if (!ProjectionKey.IsValid())
	{
		UE_LOG(LogSimpleQuestState, Error, TEXT("Cannot reserve '%s' for quests. A world writer already owns an overlapping namespace."), *FQuestTagComposer::StateNamespace);
		return;
	}
	Delivery = MakeShared<FSignalDeliveryDomain>();
	if (auto* Signals = GetGameInstance()->GetSubsystem<USignalSubsystem>())
	{
		for (auto* Type : {FQuestEventBase::StaticStruct(), FQuestlineStartRequestEvent::StaticStruct(),
			FQuestActivationGroupTriggeredEvent::StaticStruct(), FQuestTriggerFiredEvent::StaticStruct(),
			FQuestRewardGrantedEvent::StaticStruct()})
			Signals->BindLifetime(Type, Delivery.ToSharedRef());
	}
	WorldCleanupHandle = FWorldDelegates::OnWorldCleanup.AddUObject(this, &UQuestStateSubsystem::HandleWorldCleanup);
}

void UQuestStateSubsystem::Deinitialize()
{
	FWorldDelegates::OnWorldCleanup.Remove(WorldCleanupHandle);
	WorldCleanupHandle.Reset();
	Super::Deinitialize();
}

double UQuestStateSubsystem::GetQuestTime() const
{
	const UWorld* World = GetWorld();
	if (!World) return AccumulatedPlaySeconds;

	// A world the clock has not rebased in started its TimeSeconds at zero, so its base is zero; the previous world's
	// contribution was folded at that world's cleanup.
	const double Base = (World == ClockWorld.Get()) ? CurrentWorldBaseSeconds : 0.0;
	return AccumulatedPlaySeconds + (World->GetTimeSeconds() - Base);
}

void UQuestStateSubsystem::HandleWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources)
{
	// Only this instance's current world contributes; other game instances' worlds (a second PIE client) and editor
	// worlds pass through here too.
	if (!World || World != GetWorld()) return;

	const double Base = (World == ClockWorld.Get()) ? CurrentWorldBaseSeconds : 0.0;
	const double Folded = World->GetTimeSeconds() - Base;
	AccumulatedPlaySeconds += Folded;
	ClockWorld = nullptr;
	CurrentWorldBaseSeconds = 0.0;

	UE_LOG(LogSimpleQuestState, Verbose, TEXT("UQuestStateSubsystem::HandleWorldCleanup : folded %.2fs of play from '%s' (quest time now %.2fs)"),
		Folded,
		*World->GetName(),
		AccumulatedPlaySeconds);
}

const FQuestResolutionRecord* UQuestStateSubsystem::GetQuestResolution(FGameplayTag QuestTag) const
{
	return QuestResolutions.Find(QuestTag);
}

bool UQuestStateSubsystem::HasResolved(FGameplayTag QuestTag) const
{
	for (const FGameplayTag& Tag : ResolveCanonicalTags(QuestTag))
	{
		if (QuestResolutions.Contains(Tag)) return true;
	}
	return false;
}

bool UQuestStateSubsystem::HasResolvedWith(FGameplayTag QuestTag, FGameplayTag OutcomeTag) const
{
	if (!QuestTag.IsValid() || !OutcomeTag.IsValid()) return false;
	for (const FGameplayTag& Tag : ResolveCanonicalTags(QuestTag))
	{
		if (const TSet<FGameplayTag>* OutcomeSet = ResolvedOutcomesByQuest.Find(Tag))
		{
			if (OutcomeSet->Contains(OutcomeTag)) return true;
		}
	}
	return false;
}

bool UQuestStateSubsystem::HasResolvedAtPath(FGameplayTag QuestTag, FName PathIdentity) const
{
	if (!QuestTag.IsValid() || PathIdentity.IsNone()) return false;
	for (const FGameplayTag& Tag : ResolveCanonicalTags(QuestTag))
	{
		if (const TSet<FName>* PathSet = ResolvedPathsByQuest.Find(Tag))
		{
			if (PathSet->Contains(PathIdentity)) return true;
		}
	}
	return false;
}

bool UQuestStateSubsystem::HasAnyQuestResolvedWith(FGameplayTag OutcomeTag) const
{
	if (!OutcomeTag.IsValid()) return false;
	for (const FGameplayTag& Recorded : ResolvedOutcomes)
	{
		if (Recorded.MatchesTag(OutcomeTag)) return true;
	}
	return false;
}

int32 UQuestStateSubsystem::GetResolutionCount(FGameplayTag QuestTag) const
{
    // ForEachPerspective already materializes events in arrival order, including direct use of the asset.
    const auto* Record = QuestResolutions.Find(QuestTag);
    return Record ? Record->GetCount() : 0;
}

TArray<FQuestResolutionEntry> UQuestStateSubsystem::GetResolutionHistory(FGameplayTag QuestTag) const
{
    const auto* Record = QuestResolutions.Find(QuestTag);
    return Record ? Record->History : TArray<FQuestResolutionEntry>();
}

void UQuestStateSubsystem::RecordActivationRefusal(FGameplayTag QuestTag, EQuestActivationBlocker Reason, double RefusalTime)
{
	if (!QuestTag.IsValid()) return;

	// Multi-perspective write, symmetric with RecordResolution: a refusal must be readable through whichever spelling
	// the querying surface holds, or an alias-perspective consumer sees a quest that was never refused.
	ForEachPerspective(QuestTag, [&](FGameplayTag Perspective)
	{
		FQuestRefusalRecord& Record = QuestRefusals.FindOrAdd(Perspective);
		FQuestRefusalEntry& Entry = Record.History.Emplace_GetRef();
		Entry.Reason = Reason;
		Entry.RefusalTime = RefusalTime;

		const int32 Excess = Record.History.Num() - FQuestRefusalRecord::MaxEntries;
		if (Excess > 0) Record.History.RemoveAt(0, Excess, EAllowShrinking::No);
	});

	UE_LOG(LogSimpleQuestState, Verbose, TEXT("UQuestStateSubsystem::RecordActivationRefusal : '%s' reason=%d at t=%.2fs"),
		*QuestTag.ToString(),
		(int32)Reason, RefusalTime);
	OnAnyRegistryChanged.Broadcast();
}

TArray<FQuestRefusalEntry> UQuestStateSubsystem::GetRefusalHistory(FGameplayTag QuestTag) const
{
	if (const FQuestRefusalRecord* Record = QuestRefusals.Find(QuestTag)) return Record->History;
	return TArray<FQuestRefusalEntry>();
}

FQuestResolutionEntry UQuestStateSubsystem::GetLatestResolution(FGameplayTag QuestTag) const
{
	if (const FQuestResolutionRecord* Record = QuestResolutions.Find(QuestTag))
	{
		if (const FQuestResolutionEntry* Latest = Record->GetLatest())
		{
			return *Latest;
		}
	}
	return FQuestResolutionEntry();
}

const FQuestEntryRecord* UQuestStateSubsystem::GetQuestEntry(FGameplayTag QuestTag) const
{
	return QuestEntries.Find(QuestTag);
}

bool UQuestStateSubsystem::HasEntered(FGameplayTag QuestTag) const
{
	for (const FGameplayTag& Tag : ResolveCanonicalTags(QuestTag))
	{
		if (QuestEntries.Contains(Tag)) return true;
	}
	return false;
}

bool UQuestStateSubsystem::HasEnteredWith(FGameplayTag QuestTag, FGameplayTag IncomingOutcomeTag) const
{
	if (!QuestTag.IsValid() || !IncomingOutcomeTag.IsValid()) return false;
	for (const FGameplayTag& Tag : ResolveCanonicalTags(QuestTag))
	{
		if (const TSet<FGameplayTag>* OutcomeSet = EnteredOutcomesByQuest.Find(Tag))
		{
			if (OutcomeSet->Contains(IncomingOutcomeTag)) return true;
		}
	}
	return false;
}

bool UQuestStateSubsystem::HasEnteredFrom(FGameplayTag QuestTag, FName EntrySource, FGameplayTag IncomingOutcomeTag) const
{
	if (EntrySource.IsNone()) return false;
	const FQuestEntryRecord* Record = QuestEntries.Find(QuestTag);
	return Record && Record->History.ContainsByPredicate([EntrySource, IncomingOutcomeTag](const FQuestEntryArrival& Entry)
	{
		return Entry.PathIdentity == EntrySource && (!IncomingOutcomeTag.IsValid() || Entry.IncomingOutcomeTag == IncomingOutcomeTag);
	});
}

int32 UQuestStateSubsystem::GetEntryCount(FGameplayTag QuestTag) const
{
    // ForEachPerspective already materializes events in arrival order, including direct use of the asset.
    const auto* Record = QuestEntries.Find(QuestTag);
    return Record ? Record->GetCount() : 0;
}

TArray<FQuestEntryArrival> UQuestStateSubsystem::GetEntryHistory(FGameplayTag QuestTag) const
{
    const auto* Record = QuestEntries.Find(QuestTag);
    return Record ? Record->History : TArray<FQuestEntryArrival>();
}

FQuestEntryArrival UQuestStateSubsystem::GetLatestEntry(FGameplayTag QuestTag) const
{
	if (const FQuestEntryRecord* Record = QuestEntries.Find(QuestTag))
	{
		if (const FQuestEntryArrival* Latest = Record->GetLatest())
		{
			return *Latest;
		}
	}
	return FQuestEntryArrival();
}

FQuestPhaseSnapshot UQuestStateSubsystem::GetQuestPhase(FGameplayTag QuestTag) const
{
	if (!IsKnownQuestTag(QuestTag))
	{
		// Loud on purpose, like GetDisplayName: an unknown tag is a typo or an unregistered asset, and NotReached would
		// otherwise pass for a true answer. A known tag with no facts yet returns NotReached silently.
		UE_LOG(LogSimpleQuestState, Warning, TEXT("UQuestStateSubsystem::GetQuestPhase : '%s' is not a known quest tag - returning NotReached"),
			*QuestTag.ToString());
		return FQuestPhaseSnapshot();
	}
	return FQuestLifecycleQuery::GetPhase(ResolveWorldState(), this, QuestTag);
}

TArray<FQuestActivationBlocker> UQuestStateSubsystem::QueryQuestActivationBlockers(FGameplayTag QuestTag) const
{
	TArray<FQuestActivationBlocker> Out;

	// 1. UnknownQuest - early return; no other checks meaningful for unregistered tags.
	if (!FQuestTagComposer::IsTagRegisteredInRuntime(QuestTag))
	{
		FQuestActivationBlocker Blocker;
		Blocker.Reason = EQuestActivationBlocker::UnknownQuest;
		Out.Add(Blocker);
		return Out;
	}

	UWorldStateSubsystem* WS = ResolveWorldState();
	if (!WS) return Out;

	// Resolve canonical placements so quest-by-name lifecycle checks consider every active placement (standalone
	// + every aliased contextual). Without this, a quest reached only through a LinkedQuestline can never be given
	// - the giver fires against the standalone-perspective tag (which has no PendingGiver fact set when only the
	// inlined placement is active), and an exact-match check would refuse the give with NotPendingGiver despite
	// the inlined placement being ready to receive. Top-level / non-aliased input collapses to a single iteration.
	const TArray<FGameplayTag> CanonicalTags = ResolveCanonicalTags(QuestTag);
	auto AnyCanonical = [&CanonicalTags](TFunctionRef<bool(const FGameplayTag&)> Predicate) -> bool
	{
		for (const FGameplayTag& CanonicalTag : CanonicalTags)
		{
			if (Predicate(CanonicalTag)) return true;
		}
		return false;
	};

	// State-fact blockers (in declared priority order - designer can early-return on first match).

	// 2. AlreadyLive - terminal for Steps. Containers (UQuest wrappers) are exempt: their Live fact is derived
	//    from inner Step state, so a give forwarding activation to a Live wrapper with mixed-Live inner Steps is
	//    valid - exactly the path the path-aware giver gate targets. Step Live blocks because Steps own
	//    their Live state directly and re-activation while Live would corrupt lifecycle invariants.
	if (AnyCanonical([WS, this](const FGameplayTag& Tag) { return FQuestLifecycleQuery::IsLive(WS, Tag) && !IsContainerTag(Tag); }))
	{
		FQuestActivationBlocker Blocker;
		Blocker.Reason = EQuestActivationBlocker::AlreadyLive;
		Out.Add(Blocker);
	}

	// 3. Blocked - terminal until ClearBlocked.
	if (AnyCanonical([WS](const FGameplayTag& Tag) { return FQuestLifecycleQuery::IsBlocked(WS, Tag); }))
	{
		FQuestActivationBlocker Blocker;
		Blocker.Reason = EQuestActivationBlocker::Blocked;
		Out.Add(Blocker);
	}

	// 4. NotPendingGiver - quest hasn't been activated to giver-offer state on any placement. The give can target
	//    whichever placement is in PendingGiver; only refuse when none is.
	if (!AnyCanonical([WS](const FGameplayTag& Tag) { return FQuestLifecycleQuery::IsPendingGiver(WS, Tag); }))
	{
		FQuestActivationBlocker Blocker;
		Blocker.Reason = EQuestActivationBlocker::NotPendingGiver;
		Out.Add(Blocker);
	}

	// 5. PrereqUnmet - read cached prereq status. Manager pushes this on giver-branch entry and on enablement-
	//    watch transitions, so the cache reflects the current evaluation. Walk canonicals so the cache entry from
	//    whichever placement was activated is found, even when the give event fires against the standalone-form
	//    alias and the inlined placement holds the cached status.
	for (const FGameplayTag& CanonicalTag : CanonicalTags)
	{
		const FQuestPrereqStatus* Cached = CachedPrereqStatus.Find(CanonicalTag);
		if (Cached && !Cached->bIsAlways && !Cached->bSatisfied)
		{
			FQuestActivationBlocker Blocker;
			Blocker.Reason = EQuestActivationBlocker::PrereqUnmet;
			for (const FQuestPrereqLeafStatus& Leaf : Cached->Leaves)
			{
				if (!Leaf.bSatisfied) Blocker.UnsatisfiedLeafTags.Add(Leaf.LeafTag);
			}
			Out.Add(Blocker);
			break;  // First unsatisfied placement reported; aggregate-leaf detail comes from that placement's cache.
		}
	}
	return Out;
}

FQuestPrereqStatus UQuestStateSubsystem::GetQuestPrereqStatus(FGameplayTag QuestTag) const
{
	const FQuestPrereqStatus* First = nullptr;
	for (const auto Address : ResolveCanonicalTags(QuestTag))
	{
		if (const auto* Prepared = CachedPrereqStatus.Find(Address))
		{
			if (Prepared->bSatisfied) return *Prepared;
			if (!First) First = Prepared;
		}
	}
	if (First) return *First;
	FQuestPrereqStatus Unknown;
	Unknown.bSatisfied = false;
	return Unknown;
}

bool UQuestStateSubsystem::TryClaimCompletion(FGameplayTag QuestTag, FGameplayTag Outcome, FName Scope, const FOriginatingEventID& Event)
{
	if (!Event.CompletionGuid.IsValid() || Scope.IsNone()) return true;
	bool bAlreadyPublished = false;
	PublishedGraphCompletions.Add({QuestTag, Outcome, Scope, Event.CompletionGuid}, &bAlreadyPublished);
	return !bAlreadyPublished;
}

void UQuestStateSubsystem::RecordResolution(FGameplayTag QuestTag, FGameplayTag OutcomeTag, FName PathIdentity, double ResolutionTime,
	EQuestResolutionSource Source, const FOriginatingEventID& OriginatingEventID, FName PublicationScope, bool bWrapperCompletion)
{
	if (!QuestTag.IsValid()) return;

	// Multi-perspective registry write: append the resolution entry at the canonical AND every AssetScopedAlias.
	// Symmetric with WorldState's multi-perspective fact write and the bus's multichannel publish - registry
	// iterators (QSV, future telemetry) see the resolution at every perspective without per-row alias-walking.
	// F.3's event-keyed deduplication gate in the cascade ensures one logical RecordResolution call per logical event;
	// the splay across perspectives is a single write fanned out, not multiple cascade-driven calls.
	ForEachPerspective(QuestTag, [&](FGameplayTag Perspective)
	{
		FQuestResolutionRecord& Record = QuestResolutions.FindOrAdd(Perspective);
		FQuestResolutionEntry& Entry = Record.History.Emplace_GetRef();
		Entry.OutcomeTag = OutcomeTag;
		Entry.PathIdentity = PathIdentity;
		Entry.ResolutionTime = ResolutionTime;
		Entry.Source = Source;
		Entry.PublicationScope = PublicationScope;
		Entry.bWrapperCompletion = bWrapperCompletion;
		if (!PublicationScope.IsNone()) Entry.CompletionGuid = OriginatingEventID.CompletionGuid;

		// Index maintenance for HasResolvedWith (outcome-keyed). Skipped when OutcomeTag is invalid (the "resolve
		// without specifying an outcome" case via the BP ResolveQuest helper). TSet handles deduplication so repeat
		// resolutions with the same outcome don't bloat the set.
		if (OutcomeTag.IsValid())
		{
			ResolvedOutcomesByQuest.FindOrAdd(Perspective).Add(OutcomeTag);
		}

		// Index maintenance for HasResolvedAtPath (path-keyed). Skipped when PathIdentity is NAME_None (external
		// API resolves and graph-level wrapper completions don't carry a path). TSet handles deduplication for
		// repeat resolutions through the same path.
		if (!PathIdentity.IsNone())
		{
			ResolvedPathsByQuest.FindOrAdd(Perspective).Add(PathIdentity);
		}
	});
	
	// Session-wide flat outcome index (new) - one insert; perspectives don't affect the outcome itself
	if (OutcomeTag.IsValid())
	{
		ResolvedOutcomes.Add(OutcomeTag);
	}

	UE_LOG(LogSimpleQuestState, Log, TEXT("QuestResolutions: appended '%s' outcome='%s' path='%s' source=%s (resolution #%d at t=%.2fs)"),
		*QuestTag.ToString(),
		*OutcomeTag.ToString(),
		*PathIdentity.ToString(),
		Source == EQuestResolutionSource::External ? TEXT("External") : TEXT("Graph"),
		QuestResolutions.FindOrAdd(QuestTag).History.Num(),
		ResolutionTime);

	// Broadcast on the resolved quest's tag channel + each AssetScopedAliasTag + the outcome tag itself.
	// Outcome-channel publish lets subscribers bind on a specific outcome tag (or a parent outcome tag for
	// hierarchical fan-in) without needing to subscribe per-quest and filter payloads. Reputation systems,
	// achievement trackers, telemetry, and audio cue layers benefit from binding by outcome directly.
	// Bus deduplication means subscribers on both the quest channel and the outcome channel receive one callback.
	const TArray<FGameplayTag> OutcomeChannels = { OutcomeTag };
	PublishWithAliases(
		ResolveSignalSubsystem(),
		QuestTag,
		AssetScopedAliasTagsByContextualTag,
		FQuestResolutionRecordedEvent(QuestTag, OutcomeTag, PathIdentity, ResolutionTime, Source, OriginatingEventID),
		OutcomeChannels);

	OnAnyRegistryChanged.Broadcast();
}

FOriginatingEventID UQuestStateSubsystem::GetPathFactWriteEventID(FGameplayTag PathFactTag) const
{
	return PathFactWriteEventIDs.FindRef(PathFactTag);
}

void UQuestStateSubsystem::StampPathFactWriteEventID(FGameplayTag PathFactTag, const FOriginatingEventID& EventID)
{
	if (PathFactTag.IsValid() && EventID.IsValid())
	{
		PathFactWriteEventIDs.Add(PathFactTag, EventID);
	}
}

void UQuestStateSubsystem::ClearPathFactWriteEventID(FGameplayTag PathFactTag)
{
	PathFactWriteEventIDs.Remove(PathFactTag);
}

void UQuestStateSubsystem::RecordEntry(
	FGameplayTag QuestTag,
	FGameplayTag SourceQuestTag,
	FGameplayTag IncomingOutcomeTag,
	double EntryTime,
	EQuestActivationProvenance Provenance,
	const FQuestObjectiveActivationParams& ActivationParamsSnapshot,
	FName PathIdentity,
	const FOriginatingEventID& OriginatingEventID, AActor* Giver)
{
	if (!QuestTag.IsValid()) return;

	// One number for the whole start, taken before the fan-out below. The perspectives are the same arrival filed under
	// several spellings, so giving them separate sequences would set a tag's canonical and alias forms sorting against
	// each other - and the comparator may be handed either.
	const int32 Sequence = NextEntrySequence++;

	// Multi-perspective registry write - see RecordResolution for the symmetry rationale.
	ForEachPerspective(QuestTag, [&](FGameplayTag Perspective)
	{
		FQuestEntryRecord& Record = QuestEntries.FindOrAdd(Perspective);
		FQuestEntryArrival& Entry = Record.History.Emplace_GetRef();
		Entry.SourceQuestTag = SourceQuestTag;
		Entry.IncomingOutcomeTag = IncomingOutcomeTag;
		Entry.EntryTime = EntryTime;
		Entry.EntrySequence = Sequence;
		Entry.Provenance = Provenance;
		Entry.ActivationParamsSnapshot = ActivationParamsSnapshot;
		Entry.GiverRef = Giver;
		Entry.InstigatorRef = ActivationParamsSnapshot.Instigator.Get();   // save-stable soft form of the live giver/instigator
		Entry.PathIdentity = PathIdentity;

		if (IncomingOutcomeTag.IsValid())
		{
			EnteredOutcomesByQuest.FindOrAdd(Perspective).Add(IncomingOutcomeTag);
		}
	});

	const AActor* GiverActor = Giver;
	UE_LOG(LogSimpleQuestState, Log,
	// t is printed to microseconds rather than hundredths because EntryTime is an ORDERING KEY, not just a
	// readout: two entries in the same tick carry the bitwise-identical GetQuestTime stamp, and at two decimals
	// that is indistinguishable from two entries a few milliseconds apart. The question "did these tie" is one
	// the ordering work has to answer, and it cannot be answered at the old precision.
	TEXT("QuestEntries: appended '%s' source='%s' outcome='%s' provenance=%s giver='%s' path='%s' targetActors=%d targetClasses=%d numRequired=%d (entry #%d at t=%.6fs seq=%d)"),		*QuestTag.ToString(),
		*SourceQuestTag.ToString(),
		*IncomingOutcomeTag.ToString(),
		*UEnum::GetValueAsString(Provenance),
		GiverActor ? *GiverActor->GetName() : TEXT("null"),
		*PathIdentity.ToString(),
		ActivationParamsSnapshot.Config.TargetActors.Num(),
		ActivationParamsSnapshot.Config.TargetClasses.Num(),
		ActivationParamsSnapshot.Config.NumElementsRequired,
		QuestEntries.FindOrAdd(QuestTag).History.Num(),
		EntryTime,
		Sequence);

	// Broadcast on the destination quest's tag channel + each AssetScopedAliasTag + the incoming outcome tag.
	// PrereqLeafSubscription consumers routed by Leaf_Entry listen here and trigger expression re-evaluation;
	// designers can also subscribe directly for cascade-attribution audit / logging or to react when ANY quest
	// is entered via a specific outcome route (matched at the outcome-tag channel). The event's payload
	// preserves the legacy (QuestTag, SourceQuestTag, IncomingOutcomeTag, EntryTime) shape - subscribers
	// wanting the new provenance / snapshot fields read the latest entry from the registry on receipt.
	// Bus deduplication collapses delivery to one callback per subscriber across the channel set.
	const TArray<FGameplayTag> IncomingOutcomeChannels = { IncomingOutcomeTag };
	PublishWithAliases(
		ResolveSignalSubsystem(),
		QuestTag,
		AssetScopedAliasTagsByContextualTag,
		FQuestEntryRecordedEvent(QuestTag, SourceQuestTag, IncomingOutcomeTag, EntryTime),
		IncomingOutcomeChannels);

	OnAnyRegistryChanged.Broadcast();
}

TArray<FGameplayTag> UQuestStateSubsystem::GetQuestTagsUnderPrefix(FGameplayTag Prefix) const
{
	TArray<FGameplayTag> Out;
	if (!Prefix.IsValid()) return Out;
	Out.Reserve(KnownQuests.Num() + ContextualTagsByAssetScopedTag.Num());

	// ContextualTags from KnownQuests - the parent-context perspective on each compiled node.
	for (const TPair<FGameplayTag, FQuestRuntimeRecord>& Pair : KnownQuests)
	{
		// MatchesTag returns true when the iterated key is Prefix or a descendant of Prefix - the live signal
		// bus's hierarchical-walk semantic, applied to the registered-tag set rather than the publish stream.
		if (!Pair.Key.MatchesTag(Prefix)) continue;

		// One entry per NODE. An alias key is another spelling of a canonical that the loop below resolves for us; listing it
		// here as well hands a broad subscriber two reconstructions of one node - the catch-up twin of a double publish. A key
		// that is an alias AND a node in its own right (an asset both placed and started standalone) keeps its place through
		// bHasNodeInstance.
		// Same rule for a placement's inner asset identity: it carries the wrapper's mirrored facts, but it is the wrapper
		// seen from the asset's side, not a second node. The loop below resolves it to the wrapper(s) it speaks for. An
		// identity that is ALSO a standalone run of the same asset keeps its place through bHasNodeInstance.
		const bool bIsPerspectiveKey = ContextualTagsByAssetScopedTag.Contains(Pair.Key) || PlacementsByIdentity.Contains(Pair.Key);
		if (bIsPerspectiveKey && !Pair.Value.bHasNodeInstance) continue;

		Out.AddUnique(Pair.Key);
	}

	// AssetScopedAliasTags - the inner-asset perspective. Cross-asset subscribers binding to an alias-shape
	// prefix expect to enumerate the canonicals their subscription would legitimately reach via the bus's
	// hierarchical-walk semantic. Resolve alias-prefix matches to their underlying canonicals (the value side
	// of the forward map) so callers get a uniform canonical-tag set for fact lookups, instance lookups, and
	// any other key-by-canonical operation. AddUnique handles the case where a canonical reaches the result
	// via both the direct KnownQuests match (above) AND an alias-prefix match here.
	for (const TPair<FGameplayTag, TArray<FGameplayTag>>& Pair : ContextualTagsByAssetScopedTag)
	{
		if (Pair.Key.MatchesTag(Prefix))
		{
			for (const FGameplayTag& Canonical : Pair.Value)
			{
				Out.AddUnique(Canonical);
			}
		}
	}

	// Placement identities - a subscription bound at an inner asset's own tag reaches the wrapper(s) placing that asset,
	// exactly as the live publish reaches it through the identity channel.
	for (const TPair<FGameplayTag, TArray<FGameplayTag>>& Pair : PlacementsByIdentity)
	{
		if (Pair.Key.MatchesTag(Prefix))
		{
			for (const FGameplayTag& Wrapper : Pair.Value)
			{
				Out.AddUnique(Wrapper);
			}
		}
	}

	return Out;
}

TArray<FGameplayTag> UQuestStateSubsystem::GetChildQuestTags(FGameplayTag ParentTag) const
{
	TArray<FGameplayTag> Out;
	if (!ParentTag.IsValid()) return Out;

	for (const FGameplayTag& Canonical : GetQuestTagsUnderPrefix(ParentTag))
	{
		if (Canonical == ParentTag) continue;

		// A direct child sits exactly one level below the parent. Test the canonical spelling first, then each alias
		// perspective, so a parent given in the inner asset's own spelling finds the placements' children too.
		bool bDirectChild = (Canonical.RequestDirectParent() == ParentTag);
		if (!bDirectChild)
		{
			for (const FGameplayTag& Alias : GetAssetScopedAliasTagsForCanonical(Canonical))
			{
				if (Alias.RequestDirectParent() == ParentTag) { bDirectChild = true; break; }
			}
		}
		if (bDirectChild) Out.AddUnique(Canonical);
	}

	// Lexical order by full tag: stable and explicable, which is all the framework can promise until the compiler stamps an
	// authored order. Consumers that need play order or graph order should not read one into this.
	Out.Sort([](const FGameplayTag& A, const FGameplayTag& B) { return A.ToString() < B.ToString(); });

	UE_LOG(LogSimpleQuestState, Verbose, TEXT("UQuestStateSubsystem::GetChildQuestTags : '%s' -> %d direct child(ren)"),
		*ParentTag.ToString(),
		Out.Num());
	return Out;
}

bool UQuestStateSubsystem::IsKnownQuestTag(FGameplayTag QuestTag) const
{
	if (!QuestTag.IsValid()) return false;
	if (KnownQuests.Contains(QuestTag)) return true;
	// Alias case - registered through the alias index even though not in KnownQuests directly.
	return ContextualTagsByAssetScopedTag.Contains(QuestTag);
}

int32 UQuestStateSubsystem::GetKnownQuestTagCount() const
{
	return KnownQuests.Num();
}

const FQuestRuntimeRecord* UQuestStateSubsystem::GetQuestRuntimeRecord(FGameplayTag QuestTag) const
{
	return KnownQuests.Find(QuestTag);
}

AActor* UQuestStateSubsystem::GetLastGiverActor(FGameplayTag QuestTag) const
{
	// Only a give has a giver. The record credits an instigator for every start - the completer of the source for a
	// cascade - and reporting that actor as the giver put the player in the Entries tab's giver column and, worse, in the
	// GiverActor of a caught-up STARTED that the live STARTED never carried.
	if (const FQuestEntryRecord* Record = QuestEntries.Find(QuestTag))
	{
		if (const FQuestEntryArrival* Latest = Record->GetLatest())
		{
			if (Latest->Provenance == EQuestActivationProvenance::GiverGate)
			{
				return Latest->GiverRef.IsNull() ? Latest->InstigatorRef.Get() : Latest->GiverRef.Get();
			}
			UE_LOG(LogSimpleQuestState, VeryVerbose, TEXT("GetLastGiverActor: '%s' - last start was %s, not a give; no giver"),
				*QuestTag.ToString(), *UEnum::GetValueAsString(Latest->Provenance));
		}
	}
	return nullptr;
}

AActor* UQuestStateSubsystem::GetLastInstigatorActor(FGameplayTag QuestTag) const
{
	if (const FQuestEntryRecord* Record = QuestEntries.Find(QuestTag))
	{
		if (const FQuestEntryArrival* Latest = Record->GetLatest())
		{
			return Latest->InstigatorRef.Get();
		}
	}
	return nullptr;
}

EQuestActivationProvenance UQuestStateSubsystem::GetLastActivationProvenance(FGameplayTag QuestTag) const
{
	if (const FQuestEntryRecord* Record = QuestEntries.Find(QuestTag))
	{
		if (const FQuestEntryArrival* Latest = Record->GetLatest())
		{
			return Latest->Provenance;
		}
	}
	return EQuestActivationProvenance::Unknown;
}

FQuestObjectiveActivationParams UQuestStateSubsystem::GetLastActivationParamsSnapshot(FGameplayTag QuestTag) const
{
	if (const FQuestEntryRecord* Record = QuestEntries.Find(QuestTag))
	{
		if (const FQuestEntryArrival* Latest = Record->GetLatest())
		{
			return Latest->ActivationParamsSnapshot;
		}
	}
	return FQuestObjectiveActivationParams();
}

FName UQuestStateSubsystem::GetLastPathIdentity(FGameplayTag QuestTag) const
{
	if (const FQuestEntryRecord* Record = QuestEntries.Find(QuestTag))
	{
		if (const FQuestEntryArrival* Latest = Record->GetLatest())
		{
			return Latest->PathIdentity;
		}
	}
	return NAME_None;
}

void UQuestStateSubsystem::RegisterQuestTag(FGameplayTag QuestTag, bool bNodeInstance)
{
	if (!QuestTag.IsValid()) return;

	// Idempotent on repeat calls: earliest RegisteredTime wins, and a later call can only PROMOTE the record to a node
	// instance, never demote it. Promotion is the normal path for a canonical - the compiled display preload registers every
	// spelling ahead of any graph, so the record already exists by the time the node itself registers.
	const bool bIsNew = !KnownQuests.Contains(QuestTag);
	FQuestRuntimeRecord& Record = KnownQuests.FindOrAdd(QuestTag);
	if (bIsNew)
	{
		Record.RegisteredTime = GetQuestTime();
	}
	const bool bPromoted = bNodeInstance && !Record.bHasNodeInstance;
	Record.bHasNodeInstance |= bNodeInstance;

	if (!bIsNew && !bPromoted) return;   // nothing changed - keeps the registry-changed multicast honest

	UE_LOG(LogSimpleQuestState, Verbose,
		TEXT("UQuestStateSubsystem::RegisterQuestTag : '%s' %s (node instance=%d, KnownQuests count=%d, RegisteredTime=%.2fs)"),
		*QuestTag.ToString(),
		bIsNew ? TEXT("registered") : TEXT("promoted"),
		Record.bHasNodeInstance ? 1 : 0,
		KnownQuests.Num(),
		Record.RegisteredTime);

	OnAnyRegistryChanged.Broadcast();
}

void UQuestStateSubsystem::UpdateQuestPrereqStatus(FGameplayTag QuestTag, const FQuestPrereqStatus& Status)
{
	if (!QuestTag.IsValid()) return;

	CachedPrereqStatus.Add(QuestTag, Status);
	UE_LOG(LogSimpleQuestState, Verbose, TEXT("UQuestStateSubsystem::UpdateQuestPrereqStatus : '%s' bSatisfied=%d (leaves=%d)"),
		*QuestTag.ToString(),
		Status.bSatisfied ? 1 : 0,
		Status.Leaves.Num());
	OnAnyRegistryChanged.Broadcast();
}

void UQuestStateSubsystem::ClearQuestPrereqStatus(FGameplayTag QuestTag)
{
	if (!QuestTag.IsValid()) return;

	CachedPrereqStatus.Remove(QuestTag);

	OnAnyRegistryChanged.Broadcast();
}

UWorldStateSubsystem* UQuestStateSubsystem::ResolveWorldState() const
{
	if (UGameInstance* GI = GetGameInstance())
	{
		return GI->GetSubsystem<UWorldStateSubsystem>();
	}
	return nullptr;
}

USignalSubsystem* UQuestStateSubsystem::ResolveSignalSubsystem() const
{
	if (UGameInstance* GI = GetGameInstance())
	{
		return GI->GetSubsystem<USignalSubsystem>();
	}
	return nullptr;
}

void UQuestStateSubsystem::RegisterContainerTag(FGameplayTag QuestTag)
{
	if (QuestTag.IsValid())
	{
		ContainerTags.Add(QuestTag);
	}
}

bool UQuestStateSubsystem::IsContainerTag(FGameplayTag QuestTag) const
{
	if (!QuestTag.IsValid()) return false;
	for (const FGameplayTag& Tag : ResolveCanonicalTags(QuestTag))
	{
		if (ContainerTags.Contains(Tag)) return true;
	}
	return false;
}

void UQuestStateSubsystem::RegisterAlias(FGameplayTag AssetScopedTag, FGameplayTag ContextualTag)
{
	if (!AssetScopedTag.IsValid() || !ContextualTag.IsValid()) return;
	if (AssetScopedTag == ContextualTag) return;  // top-level content - no aliasing needed

	ContextualTagsByAssetScopedTag.FindOrAdd(AssetScopedTag).AddUnique(ContextualTag);
	AssetScopedAliasTagsByContextualTag.FindOrAdd(ContextualTag).AddUnique(AssetScopedTag);

	UE_LOG(LogSimpleQuestState, Verbose,
		TEXT("UQuestStateSubsystem::RegisterAlias : '%s' → '%s' (forward index %d alias(es), reverse index %d contextual(s))"),
		*AssetScopedTag.ToString(),
		*ContextualTag.ToString(),
		ContextualTagsByAssetScopedTag.Num(),
		AssetScopedAliasTagsByContextualTag.Num());
	
	// An alias IS a perspective tag in its own right - every alias must also appear in KnownQuests so any-perspective
	// queries resolve uniformly. Folded in here so the invariant is enforced at the API boundary rather than relying on
	// every caller to remember the pairing. RegisterQuestTag is idempotent (Contains guard); calling it on an already-
	// known alias is a no-op.
	RegisterQuestTag(AssetScopedTag);
}

TArray<FGameplayTag> UQuestStateSubsystem::ResolveCanonicalTags(FGameplayTag InputTag) const
{
	TArray<FGameplayTag> Result;
	if (!InputTag.IsValid()) return Result;

	// Always include the direct InputTag - it may be a ContextualTag with its own registry entries even when it
	// ALSO appears as a registered alias key (e.g., when both the home asset and a linking asset are active in
	// the same session, the home asset's standalone-form tag is a ContextualTag in the home compile AND an alias
	// key from the linking compile). Without this, the alias-walk shadows the direct lookup and any prereq leaf
	// referencing the home asset's standalone-form tag fails to see resolutions from the home's own compile.
	Result.Add(InputTag);

	// Alias case - append the canonical ContextualTags this alias represents. AddUnique avoids duplicates if
	// InputTag happens to also appear in the alias-walk results (e.g., self-aliasing edge cases).
	if (const TArray<FGameplayTag>* Contextuals = ContextualTagsByAssetScopedTag.Find(InputTag))
	{
		for (const FGameplayTag& Tag : *Contextuals)
		{
			Result.AddUnique(Tag);
		}
	}

	return Result;
}

TArray<FGameplayTag> UQuestStateSubsystem::GetAssetScopedAliasTagsForCanonical(FGameplayTag ContextualTag) const
{
	if (!ContextualTag.IsValid()) return {};
	if (const TArray<FGameplayTag>* Aliases = AssetScopedAliasTagsByContextualTag.Find(ContextualTag))
	{
		return *Aliases;
	}
	return {};
}

FGameplayTag UQuestStateSubsystem::GetPlacementIdentityForCanonical(FGameplayTag ContextualTag) const
{
	const FGameplayTag* Found = IdentityByPlacement.Find(ContextualTag);
	return Found ? *Found : FGameplayTag();
}

void UQuestStateSubsystem::RegisterPlacementIdentity(FGameplayTag InnerIdentityTag, FGameplayTag ContextualTag)
{
	if (!InnerIdentityTag.IsValid() || !ContextualTag.IsValid() || InnerIdentityTag == ContextualTag) return;

	PlacementsByIdentity.FindOrAdd(InnerIdentityTag).AddUnique(ContextualTag);
	IdentityByPlacement.Add(ContextualTag, InnerIdentityTag);

	UE_LOG(LogSimpleQuestState, Verbose, TEXT("UQuestStateSubsystem::RegisterPlacementIdentity : '%s' spoken for by '%s' (%d placement(s))"),
		*InnerIdentityTag.ToString(),
		*ContextualTag.ToString(),
		PlacementsByIdentity[InnerIdentityTag].Num());
}

const FQuestDisplayDataRecord* UQuestStateSubsystem::FindDisplayRecord(FGameplayTag Tag, const TCHAR* Caller) const
{
	if (!Tag.IsValid()) return nullptr;
	if (const FQuestDisplayDataRecord* Record = DisplayDataByTag.Find(Tag))
	{
		return Record;
	}

	if (IsKnownQuestTag(Tag))
	{
		// A node the compiler knows but wrote no record for: authored without a display payload. Not a fault, and at
		// Warning it drowns the log on every root-level catch-up, which asks about every node there is.
		UE_LOG(LogSimpleQuestState, Verbose, TEXT("UQuestStateSubsystem::%s : '%s' carries no display payload. Returning empty."),
			Caller, *Tag.ToString());
	}
	else
	{
		UE_LOG(LogSimpleQuestState, Warning,
			TEXT("UQuestStateSubsystem::%s : '%s' is not a known quest tag - unregistered, or the compile never ran. Returning empty."),
			Caller, *Tag.ToString());
	}
	return nullptr;
}

FText UQuestStateSubsystem::GetDisplayName(FGameplayTag Tag) const
{
	const FQuestDisplayDataRecord* Record = FindDisplayRecord(Tag, TEXT("GetDisplayName"));
	return Record ? Record->DisplayName : FText::GetEmpty();
}

FText UQuestStateSubsystem::GetDisplayDescription(FGameplayTag Tag) const
{
	const FQuestDisplayDataRecord* Record = FindDisplayRecord(Tag, TEXT("GetDisplayDescription"));
	return Record ? Record->Description : FText::GetEmpty();
}

UQuestDisplayData* UQuestStateSubsystem::GetDisplayData(FGameplayTag Tag) const
{
	const FQuestDisplayDataRecord* Record = FindDisplayRecord(Tag, TEXT("GetDisplayData"));
	return Record ? Record->DisplayData : nullptr;
}

FSimpleQuestSaveSnapshot UQuestStateSubsystem::CaptureSnapshot() const
{
	if (auto* Manager = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestManagerSubsystem>() : nullptr)
	{
		FSimpleQuestSaveSnapshot Snapshot;
		Snapshot.Version = FSimpleQuestSaveSnapshot::InvalidVersion;
		Manager->TryCaptureState(Snapshot, false);
		return Snapshot;
	}
	return ReadRegistry();
}

FSimpleQuestSaveSnapshot UQuestStateSubsystem::ReadRegistry() const
{
	FSimpleQuestSaveSnapshot Snapshot;
	Snapshot.Version = FSimpleQuestSaveSnapshot::CurrentVersion;

	if (const UGameInstance* GI = GetGameInstance())
	{
		if (const UWorldStateSubsystem* WorldState = GI->GetSubsystem<UWorldStateSubsystem>())
		{
			Snapshot.WorldFacts = WorldState->GetAllFacts();
		}
	}
	Snapshot.Resolutions = QuestResolutions;
	// Entries carry FQuestEntryArrival::ActivationParamsSnapshot, which IS SaveGame-flagged and persists across the
	// disk round-trip (only its Instigator weak-ptr is un-flagged; actor attribution rides InstigatorRef instead). The
	// restore path relies on this - RestoreQuestlineGraph re-derives an objective's IncomingParams from the persisted
	// snapshot - so do not un-flag it or stop capturing it here.
	Snapshot.Entries = QuestEntries;
	Snapshot.GateForwardHistory = GateForwardHistory;
	Snapshot.PlayTime = GetQuestTime();
	Snapshot.NextEntrySequence = NextEntrySequence;
	return Snapshot;
}

bool UQuestStateSubsystem::ApplySnapshot(const FSimpleQuestSaveSnapshot& Snapshot)
{
	if (auto* Manager = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestManagerSubsystem>() : nullptr)
		return Manager->ApplySession(Snapshot, false);
	// Detached indices (editor tooling) have no game instance services to restore.
	return ReplaceRegistry(Snapshot);
}

TMap<FGameplayTag, int32> UQuestStateSubsystem::ResolveSavedFacts(const FSimpleQuestSaveSnapshot& Snapshot)
{
	TMap<FGameplayTag, int32> Facts;
	Facts.Reserve(Snapshot.WorldFacts.Num());
	for (const auto& [SavedTag, Count] : Snapshot.WorldFacts)
	{
		int32& RestoredCount = Facts.FindOrAdd(FQuestTagComposer::ResolveStateFactRedirect(SavedTag));
		RestoredCount = FMath::Max(RestoredCount, Count);
	}
	return Facts;
}

bool UQuestStateSubsystem::ReplaceRegistry(const FSimpleQuestSaveSnapshot& Snapshot, EFactScope Scope)
{
	// Offline tooling can rebuild the indices without a world. A connected registry
	// must have reserved its projection before changing either side of the snapshot.
	auto* WorldState = GetGameInstance() ? GetGameInstance()->GetSubsystem<UWorldStateSubsystem>() : nullptr;
	if (WorldState && !ProjectionKey.IsValid()) return false;
	if (!FSimpleQuestSaveSnapshot::SupportsVersion(Snapshot.Version) || bApplyingSnapshot || bCapturingSnapshot) return false;
	const TGuardValue<bool> Applying(bApplyingSnapshot, true);

	// Unsupported layouts must be rejected before replacing the current world.
	if (Delivery && Delivery->bCleanupOnly) return false;
	++SessionGeneration;
	if (Delivery) Delivery->Generation = SessionGeneration;
	OnSnapshotApplying.Broadcast();

	ActiveObjectivesByTag.Reset();
	QuestRefusals.Reset();
	PathFactWriteEventIDs.Reset();
	CachedPrereqStatus.Reset();
	QuestResolutions = Snapshot.Resolutions;   // Layer 2 - direct overwrite of the histories
	QuestEntries = Snapshot.Entries;
	GateForwardHistory = Snapshot.GateForwardHistory;
	RebuildRegistryIndices();

	// Continue the clock from the saved value: from here on, the current world's TimeSeconds counts on top of it.
	AccumulatedPlaySeconds = Snapshot.PlayTime;
	// Clamped rather than trusted, because 0 is what a snapshot from before the counter existed carries and 0 is not a
	// sequence. Such a save's entries have none either, so there is nothing for a fresh count to collide with.
	NextEntrySequence = FMath::Max(Snapshot.NextEntrySequence, 1);
	if (const UWorld* World = GetWorld())
	{
		ClockWorld = World;
		CurrentWorldBaseSeconds = World->GetTimeSeconds();
	}
	else
	{
		ClockWorld = nullptr;
		CurrentWorldBaseSeconds = 0.0;
	}
	
	// The facts arrived in one bulk swap, which publishes no per-fact events. Anything keeping a standing claim about them
	// re-checks now (the manager forwards this to its prerequisite rules).
	if (WorldState)
	{
		// Identity redirects also apply to the derived facts in older slots, which store their full tag names.
		const auto Facts = ResolveSavedFacts(Snapshot);
		if (Scope == EFactScope::QuestsAndShared) WorldState->RestoreSnapshot(ProjectionKey, Facts);
		else WorldState->RestoreProjection(ProjectionKey, Facts);
	}

	OnSnapshotApplied.Broadcast();

	OnAnyRegistryChanged.Broadcast();           // the "registry mutated, refresh" signal
	UE_LOG(LogSimpleQuestState, Log, TEXT("ApplySnapshot: restored %d fact(s), %d resolution key(s), %d entry key(s); quest time continues from %.2fs"),
		Snapshot.WorldFacts.Num(),
		Snapshot.Resolutions.Num(),
		Snapshot.Entries.Num(),
		Snapshot.PlayTime);
	return true;
}

void UQuestStateSubsystem::RebuildRegistryIndices()
{
	ResolvedOutcomesByQuest.Reset();
	ResolvedPathsByQuest.Reset();
	ResolvedOutcomes.Reset();
	PublishedGraphCompletions.Reset();
	for (const TPair<FGameplayTag, FQuestResolutionRecord>& Pair : QuestResolutions)
	{
		for (const FQuestResolutionEntry& Entry : Pair.Value.History)
		{
			if (Entry.CompletionGuid.IsValid() && !Entry.PublicationScope.IsNone())
			{
				const FGameplayTag OutcomeKey = Entry.bWrapperCompletion ? FGameplayTag() : Entry.OutcomeTag;
				PublishedGraphCompletions.Add({Pair.Key, OutcomeKey, Entry.PublicationScope, Entry.CompletionGuid});
			}
			if (Entry.OutcomeTag.IsValid())
			{
				ResolvedOutcomesByQuest.FindOrAdd(Pair.Key).Add(Entry.OutcomeTag);
				ResolvedOutcomes.Add(Entry.OutcomeTag);
			}
			if (!Entry.PathIdentity.IsNone())
			{
				ResolvedPathsByQuest.FindOrAdd(Pair.Key).Add(Entry.PathIdentity);
			}
		}
	}

	EnteredOutcomesByQuest.Reset();
	for (const TPair<FGameplayTag, FQuestEntryRecord>& Pair : QuestEntries)
	{
		for (const FQuestEntryArrival& Arrival : Pair.Value.History)
		{
			if (Arrival.IncomingOutcomeTag.IsValid())
			{
				EnteredOutcomesByQuest.FindOrAdd(Pair.Key).Add(Arrival.IncomingOutcomeTag);
			}
		}
	}
}

void UQuestStateSubsystem::RegisterDisplayData(FGameplayTag Tag, const FText& InDisplayName, const FText& InDescription, UQuestDisplayData* InDisplayData)
{
	if (!Tag.IsValid())
	{
		return;
	}
	FQuestDisplayDataRecord& Record = DisplayDataByTag.FindOrAdd(Tag);
	Record.DisplayName = InDisplayName;
	Record.Description = InDescription;
	Record.DisplayData = InDisplayData;
}

void UQuestStateSubsystem::RegisterOrderingKeys(FGameplayTag Tag, int32 InOrderBias, int32 InAuthoredPosition,
	int32 InAuthoredSubtreeEnd)
{
	if (!Tag.IsValid())
	{
		return;
	}
	FQuestDisplayDataRecord& Record = DisplayDataByTag.FindOrAdd(Tag);
	Record.OrderBias = InOrderBias;
	Record.AuthoredPosition = InAuthoredPosition;
	Record.AuthoredSubtreeEnd = InAuthoredSubtreeEnd;
}

int32 UQuestStateSubsystem::GetAuthoredPosition(FGameplayTag Tag) const
{
	const FQuestDisplayDataRecord* Record = DisplayDataByTag.Find(Tag);
	return Record ? Record->AuthoredPosition : INDEX_NONE;
}

int32 UQuestStateSubsystem::GetAuthoredSubtreeEnd(FGameplayTag Tag) const
{
	const FQuestDisplayDataRecord* Record = DisplayDataByTag.Find(Tag);
	return Record ? Record->AuthoredSubtreeEnd : INDEX_NONE;
}

int32 UQuestStateSubsystem::GetOrderBias(FGameplayTag Tag) const
{
	// Deliberately not FindDisplayRecord: that logs a Warning for an unknown tag, and ordering asks about tags that
	// were never nodes as a matter of course. 0 is the neutral answer, so an unknown tag and an unbiased one agree.
	const FQuestDisplayDataRecord* Record = DisplayDataByTag.Find(Tag);
	return Record ? Record->OrderBias : 0;
}

void UQuestStateSubsystem::UnregisterDisplayDataForTags(const TArray<FGameplayTag>& Tags)
{
	for (const FGameplayTag& Tag : Tags)
	{
		DisplayDataByTag.Remove(Tag);
	}
}

void UQuestStateSubsystem::ClearDisplayDataRegistry()
{
	DisplayDataByTag.Empty();
}

// ── Source registry - query ────────────────────────────────────────────────────────────────────────────────

TArray<FQuestRoleSourceInfo> UQuestStateSubsystem::GetActiveTriggersForTag(FGameplayTag QueryTag) const
{
	return QueryRoleSources(QueryTag, TriggerSourcesByTag);
}

TArray<FQuestRoleSourceInfo> UQuestStateSubsystem::GetActiveGiversForTag(FGameplayTag QueryTag) const
{
	return QueryRoleSources(QueryTag, GiverSourcesByTag);
}

TArray<FQuestRoleSourceInfo> UQuestStateSubsystem::GetActiveObserversForTag(FGameplayTag QueryTag) const
{
	return QueryRoleSources(QueryTag, ObserverSourcesByTag);
}

TArray<FGameplayTag> UQuestStateSubsystem::GetActiveObjectivePlacements(FGameplayTag QueryTag) const
{
	TArray<FGameplayTag> Result;
	const auto* Manager = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestManagerSubsystem>() : nullptr;
	if (!Manager) return Result;
	UQuestObjective* Current = nullptr;
	for (const auto Tag : ResolveCanonicalTags(QueryTag))
		if (Manager->QueryObjectiveAt(Tag, Current) && Current) Result.AddUnique(Tag);
	Result.Sort([](FGameplayTag A, FGameplayTag B) { return A.GetTagName().LexicalLess(B.GetTagName()); });
	return Result;
}

UQuestObjective* UQuestStateSubsystem::GetObjectiveAtPlacement(FGameplayTag Address) const
{
	const auto* Manager = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestManagerSubsystem>() : nullptr;
	UQuestObjective* Current = nullptr;
	if (Manager) Manager->QueryObjectiveAt(Address, Current);
	return Current;
}

UQuestObjective* UQuestStateSubsystem::GetActiveObjectiveForTag(FGameplayTag QueryTag) const
{
	if (!QueryTag.IsValid()) return nullptr;
	// As in the original public registry, removal never revives a displaced
	// entry. Only the separate placement API may resolve a step directly.
	const auto Registered = [&](FGameplayTag Key) -> UQuestObjective*
	{
		const auto* Entry = ActiveObjectivesByTag.Find(Key);
		auto* Value = Entry ? Entry->Get() : nullptr;
		return Value && !Value->HasCompleted() && !Value->IsReleased() ? Value : nullptr;
	};
	if (auto* Value = Registered(QueryTag)) return Value;
	const auto* Manager = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestManagerSubsystem>() : nullptr;
	UQuestObjective* Ignored = nullptr;
	if (Manager && Manager->QueryObjectiveAt(QueryTag, Ignored)) return nullptr;
	const auto* Linked = ContextualTagsByAssetScopedTag.Find(QueryTag);
	return Linked && Linked->Num() == 1 ? Registered((*Linked)[0]) : nullptr;
}

void UQuestStateSubsystem::ReleaseTargets(const UQuestObjective& Owner)
{
	// Explicit disables have already removed their claims. Snapshot the remainder
	// because listeners can change the table during notification.
	TArray<TWeakObjectPtr<UObject>> Targets;
	for (auto It = TargetOwners.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid()) It.RemoveCurrent();
		else if (It.Value().Owners.Contains(&Owner)) Targets.Add(It.Key());
	}
	for (const auto& Target : Targets)
		if (auto* Object = Target.Get()) UpdateTarget(Owner, Object, false);
}

void UQuestStateSubsystem::UpdateTarget(const UQuestObjective& Owner, UObject* Target, bool Enable)
{
	// Update membership before calling out. An observer can change it again,
	// including acquiring the target from inside the last release.
	const TWeakObjectPtr<UObject> Key(Target);
	{
		FTargetUse& Use = TargetOwners.FindOrAdd(Key);
		for (auto It = Use.Owners.CreateIterator(); It; ++It)
			if (!It->IsValid()) It.RemoveCurrent();
		if (Enable) Use.Owners.Add(&Owner);
		else Use.Owners.Remove(&Owner);
	}
	Owner.OnEnableTarget.Broadcast(Target, Enable);
	while (auto* Use = TargetOwners.Find(Key))
	{
		if (Use->bNotifying) break;
		const bool Requested = !Use->Owners.IsEmpty();
		if (!Key.IsValid() || Use->bVisible == Requested)
		{
			if (!Requested || !Key.IsValid()) TargetOwners.Remove(Key);
			break;
		}
		Use->bVisible = Requested;
		Use->bNotifying = true;
		OnQuestTargetVisibility.Broadcast(Target, Requested);
		if (auto* Current = TargetOwners.Find(Key)) Current->bNotifying = false;
	}
}

void UQuestStateSubsystem::RegisterActiveObjective(UQuestObjective* Objective, const TArray<FGameplayTag>& TagSet)
{
	if (!Objective) return;
	for (const FGameplayTag& Tag : TagSet)
	{
		if (!Tag.IsValid()) continue;
		ActiveObjectivesByTag.Add(Tag, Objective);
	}
}

void UQuestStateSubsystem::UnregisterActiveObjective(UQuestObjective* Objective)
{
	if (!Objective) return;
	for (auto It = ActiveObjectivesByTag.CreateIterator(); It; ++It)
	{
		const TWeakObjectPtr<UQuestObjective>& Weak = It.Value();
		if (!Weak.IsValid() || Weak.Get() == Objective) It.RemoveCurrent();
	}
}

// ── Source registry - write ────────────────────────────────────────────────────────────────────────────────

void UQuestStateSubsystem::RegisterTriggerSource(UActorComponent* Component, const FGameplayTagContainer& AuthoredTags)
{
	RegisterRoleSource(Component, AuthoredTags, TriggerSourcesByTag);
}

void UQuestStateSubsystem::RegisterGiverSource(UActorComponent* Component, const FGameplayTagContainer& AuthoredTags)
{
	RegisterRoleSource(Component, AuthoredTags, GiverSourcesByTag);
}

void UQuestStateSubsystem::RegisterObserverSource(UActorComponent* Component, const FGameplayTagContainer& AuthoredTags)
{
	RegisterRoleSource(Component, AuthoredTags, ObserverSourcesByTag);
}

void UQuestStateSubsystem::UnregisterTriggerSource(UActorComponent* Component, FGameplayTag Tag)
{
	UnregisterRoleSource(Component, Tag, TriggerSourcesByTag);
}

void UQuestStateSubsystem::UnregisterGiverSource(UActorComponent* Component, FGameplayTag Tag)
{
	UnregisterRoleSource(Component, Tag, GiverSourcesByTag);
}

void UQuestStateSubsystem::UnregisterObserverSource(UActorComponent* Component, FGameplayTag Tag)
{
	UnregisterRoleSource(Component, Tag, ObserverSourcesByTag);
}

void UQuestStateSubsystem::UnregisterAllRoleSources(UActorComponent* Component)
{
	if (!Component) return;

	auto StripFrom = [Component](TMap<FGameplayTag, TArray<TWeakObjectPtr<UActorComponent>>>& Map)
	{
		for (auto It = Map.CreateIterator(); It; ++It)
		{
			It.Value().RemoveAll([Component](const TWeakObjectPtr<UActorComponent>& Weak)
				{ return !Weak.IsValid() || Weak.Get() == Component; });
			if (It.Value().IsEmpty()) It.RemoveCurrent();
		}
	};
	StripFrom(TriggerSourcesByTag);
	StripFrom(GiverSourcesByTag);
	StripFrom(ObserverSourcesByTag);
}

// ── Source registry - shared helpers ──────────────────────────────────────────────────────────────────────

TArray<FQuestRoleSourceInfo> UQuestStateSubsystem::QueryRoleSources(
	FGameplayTag QueryTag,
	const TMap<FGameplayTag, TArray<TWeakObjectPtr<UActorComponent>>>& SourceMap) const
{
	TArray<FQuestRoleSourceInfo> Results;
	if (!QueryTag.IsValid()) return Results;

	// Walk every synonym of QueryTag - canonical-or-alias, in either direction. Component registration at
	// BeginPlay can race ahead of the manager's lazy graph registration (WarmReachableGraphs cascade), leaving
	// the role-source registry holding only the authored form. Bidirectional walk at query time catches the
	// registered key regardless of which form the designer authored against.
	const TArray<FGameplayTag> KeysToCheck = BuildTagSynonymSet(QueryTag);

	TSet<TWeakObjectPtr<UActorComponent>> SeenComponents;
	for (const FGameplayTag& Key : KeysToCheck)
	{
		const TArray<TWeakObjectPtr<UActorComponent>>* Bucket = SourceMap.Find(Key);
		if (!Bucket) continue;
		for (const TWeakObjectPtr<UActorComponent>& Weak : *Bucket)
		{
			if (!Weak.IsValid()) continue;
			if (SeenComponents.Contains(Weak)) continue;
			SeenComponents.Add(Weak);

			FQuestRoleSourceInfo Info;
			Info.LiveComponent = Weak;
			Info.LiveActor = Weak->GetOwner();
			Info.MatchedVia = Key;
			Results.Add(MoveTemp(Info));
		}
	}
	return Results;
}

void UQuestStateSubsystem::RegisterRoleSource(
	UActorComponent* Component,
	const FGameplayTagContainer& AuthoredTags,
	TMap<FGameplayTag, TArray<TWeakObjectPtr<UActorComponent>>>& SourceMap)
{
	if (!Component || AuthoredTags.IsEmpty()) return;

	// Register only under the authored tag form. Bidirectional synonym walks at query time
	// (BuildTagSynonymSet) resolve the registered key regardless of which form the caller passes - keeping
	// registration uncoupled from manager graph-registration timing (which is lazy via WarmReachableGraphs and
	// may not have populated the alias index by the component's BeginPlay).
	const TWeakObjectPtr<UActorComponent> WeakComp(Component);
	for (const FGameplayTag& Authored : AuthoredTags)
	{
		if (!Authored.IsValid()) continue;
		TArray<TWeakObjectPtr<UActorComponent>>& Bucket = SourceMap.FindOrAdd(Authored);
		// Idempotent: replace any prior entry for the same component (re-register pattern preserves uniqueness).
		Bucket.RemoveAll([Component](const TWeakObjectPtr<UActorComponent>& Existing)
		{
			return !Existing.IsValid() || Existing.Get() == Component;
		});
		Bucket.Add(WeakComp);
	}
}

void UQuestStateSubsystem::UnregisterRoleSource(
	UActorComponent* Component,
	FGameplayTag Tag,
	TMap<FGameplayTag, TArray<TWeakObjectPtr<UActorComponent>>>& SourceMap)
{
	if (!Component || !Tag.IsValid()) return;

	// Registration keys under the authored tag form only (see RegisterRoleSource), so remove by that same form.
	if (TArray<TWeakObjectPtr<UActorComponent>>* Bucket = SourceMap.Find(Tag))
	{
		Bucket->RemoveAll([Component](const TWeakObjectPtr<UActorComponent>& Weak)
			{ return !Weak.IsValid() || Weak.Get() == Component; });
		if (Bucket->IsEmpty()) SourceMap.Remove(Tag);
	}
}

TArray<FGameplayTag> UQuestStateSubsystem::BuildTagSynonymSet(FGameplayTag QueryTag) const
{
	TArray<FGameplayTag> Out;
	if (!QueryTag.IsValid()) return Out;
	Out.Add(QueryTag);
	for (const FGameplayTag& Canonical : ResolveCanonicalTags(QueryTag))
	{
		Out.AddUnique(Canonical);
		for (const FGameplayTag& AliasTag : GetAssetScopedAliasTagsForCanonical(Canonical))
		{
			Out.AddUnique(AliasTag);
		}
	}
	return Out;
}


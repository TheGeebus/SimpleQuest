// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Subsystems/WorldStateSubsystem.h"
#include "Engine/GameInstance.h"
#include "Subsystems/SignalSubsystem.h"
#include "Utilities/SimpleCoreLog.h"


USignalSubsystem* UWorldStateSubsystem::GetSignalSubsystem() const
{
	const UGameInstance* GameInstance = GetGameInstance();
	return GameInstance ? GameInstance->GetSubsystem<USignalSubsystem>() : nullptr;
}

void UWorldStateSubsystem::AddFact(const FGameplayTag Tag, const EFactBroadcastMode BroadcastMode)
{
	if (!Tag.IsValid() || WriterFor(Tag).IsValid()) return;

	const int32 NewCount = ++WorldFacts.FindOrAdd(Tag);
	const bool bShouldBroadcast = BroadcastMode == EFactBroadcastMode::Always || (BroadcastMode == EFactBroadcastMode::BoundaryOnly && NewCount == 1);
	if (bShouldBroadcast)
	{
		if (USignalSubsystem* Signals = GetGameInstance()->GetSubsystem<USignalSubsystem>())
		{
			PublishFact(*Signals, Tag, true);
		}
	}
	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::AddFact: '%s' count=%d broadcast=%s"),
		*Tag.ToString(),
		NewCount,
		bShouldBroadcast ? TEXT("yes") : TEXT("no"));

	// Inspection-surface broadcast: fires on every AddFact regardless of per-tag broadcast mode (subscribers
	// care about count mutations even when they don't cross the 0/1 boundary).
	OnAnyFactChanged.Broadcast();
}

void UWorldStateSubsystem::RemoveFact(const FGameplayTag Tag, const EFactBroadcastMode BroadcastMode)
{
	RemoveFactContributions(Tag, 1, BroadcastMode);
}

void UWorldStateSubsystem::RemoveFactContributions(FGameplayTag Tag, int32 Amount, EFactBroadcastMode BroadcastMode)
{
	if (WriterFor(Tag).IsValid()) return;
	int32* Count = WorldFacts.Find(Tag);
	if (!Count || *Count <= 0 || Amount <= 0) return;

	const int32 Remaining = FMath::Max(0, *Count - Amount);
	const bool bReachedZero = Remaining == 0;
	if (bReachedZero) WorldFacts.Remove(Tag);
	else *Count = Remaining;

	const bool bShouldBroadcast = BroadcastMode == EFactBroadcastMode::Always || (BroadcastMode == EFactBroadcastMode::BoundaryOnly && bReachedZero);
	if (bShouldBroadcast)
	{
		if (USignalSubsystem* Signals = GetGameInstance()->GetSubsystem<USignalSubsystem>())
		{
			PublishFact(*Signals, Tag, false);
		}
	}
	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::RemoveFact: '%s' remaining=%d broadcast=%s"),
		*Tag.ToString(),
		Remaining,
		bShouldBroadcast ? TEXT("yes") : TEXT("no"));

	OnAnyFactChanged.Broadcast();
}

void UWorldStateSubsystem::ClearFact(const FGameplayTag Tag, const bool bSuppressBroadcast)
{
	if (WriterFor(Tag).IsValid() || !WorldFacts.Contains(Tag)) return;

	WorldFacts.Remove(Tag);
	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::ClearFact: '%s' broadcast=%s"),
		*Tag.ToString(),
		bSuppressBroadcast ? TEXT("no") : TEXT("yes"));

	if (!bSuppressBroadcast)
	{
		if (USignalSubsystem* Signals = GetGameInstance()->GetSubsystem<USignalSubsystem>())
		{
			PublishFact(*Signals, Tag, false);
		}
	}

	OnAnyFactChanged.Broadcast();
}

bool UWorldStateSubsystem::HasFact(const FGameplayTag Tag) const
{
	const int32* Count = WorldFacts.Find(Tag);
	return Count && *Count > 0;
}

int32 UWorldStateSubsystem::GetFactValue(const FGameplayTag Tag) const
{
	const int32* Count = WorldFacts.Find(Tag);
	return Count ? *Count : 0;
}

void UWorldStateSubsystem::ReplayFacts(FGameplayTag Channel, ESignalRoutingMode Routing,
	FDelegateHandle Handle, TFunctionRef<void(FGameplayTag)> Deliver)
{
	auto* Signals = GetGameInstance()->GetSubsystem<USignalSubsystem>();
	if (!Signals || !Signals->IsSubscribed(Channel, Handle)) return;
	TArray<FGameplayTag> Snapshot;
	GetFactsMatching(Channel, Routing, Snapshot);
	if (Snapshot.IsEmpty()) return;
	PublishedDuringReplay.AddDefaulted();
	const auto Generations = ProjectionGenerations;
	for (FGameplayTag Tag : Snapshot)
	{
		if (!Signals->IsSubscribed(Channel, Handle)) break;
		const auto Writer = WriterFor(Tag);
		if (Generations.FindRef(Writer) != ProjectionGenerations.FindRef(Writer)) continue;
		if (HasFact(Tag) && !PublishedDuringReplay.Last().Contains(Tag)) Deliver(Tag);
	}
	PublishedDuringReplay.Pop(EAllowShrinking::No);
}

void UWorldStateSubsystem::GetFactsMatching(const FGameplayTag Channel, const ESignalRoutingMode Routing, TArray<FGameplayTag>& OutFacts) const
{
	OutFacts.Reset();
	if (!Channel.IsValid()) return;

	// Match the bus's own delivery rule so catch-up covers exactly what a live publish would have reached: an exact
	// subscriber hears only its own tag, a descendants subscriber also hears everything beneath it. MatchesTag is
	// true when the fact IS the channel or sits under it.
	const bool bIncludeDescendants = FSignalRoutingDefaults::IncludesDescendants(Routing);
	for (const TPair<FGameplayTag, int32>& Fact : WorldFacts)
	{
		if (Fact.Value <= 0) continue;
		if (bIncludeDescendants ? Fact.Key.MatchesTag(Channel) : Fact.Key == Channel)
		{
			OutFacts.Add(Fact.Key);
		}
	}

	// TMap iteration order is not stable, so an unsorted replay would vary between runs of the same scenario and
	// hide ordering bugs until somebody else found them. Sorting costs nothing at this size and makes catch-up
	// reproducible.
	OutFacts.Sort([](const FGameplayTag& A, const FGameplayTag& B) { return A.GetTagName().LexicalLess(B.GetTagName()); });

	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::GetFactsMatching: channel='%s' routing=%s matched %d fact(s)"),
		*Channel.ToString(),
		bIncludeDescendants ? TEXT("descendants") : TEXT("exact"),
		OutFacts.Num());
}

void UWorldStateSubsystem::RestoreFacts(const TMap<FGameplayTag, int32>& InFacts)
{
    // Previous implicit partial restore, retained as the explicit shared operation below.
    // ReplaceFacts({}, InFacts, false);
    FString Reason;
    if (!TryRestoreFacts(InFacts, Reason))
        UE_LOG(LogSimpleCore, Warning, TEXT("RestoreFacts rejected. %s"), *Reason);
}

bool UWorldStateSubsystem::TryRestoreFacts(const TMap<FGameplayTag, int32>& InFacts, FString& OutReason)
{
    OutReason.Reset();
    return ReplaceFacts(EFactScope::Full, {}, InFacts, &OutReason);
}

void UWorldStateSubsystem::RestoreSharedFacts(const TMap<FGameplayTag, int32>& InFacts)
{
    ReplaceFacts(EFactScope::Shared, {}, InFacts);
}

FGuid UWorldStateSubsystem::WriterFor(FGameplayTag Key) const
{
	if (!Key.IsValid()) return {};
	const auto Name = Key.ToString();
	for (const auto& Pair : Projections)
		if (Name.StartsWith(Pair.Key)) return Pair.Value;
	return {};
}

FGuid UWorldStateSubsystem::ReserveProjection(const FString& Prefix)
{
	if (Prefix.IsEmpty()) return {};
	for (const auto& Pair : Projections)
		if (Prefix.StartsWith(Pair.Key) || Pair.Key.StartsWith(Prefix)) return {};
	return Projections.Add(Prefix, FGuid::NewGuid());
}

void UWorldStateSubsystem::RestoreProjection(FGuid Writer, const TMap<FGameplayTag, int32>& Snapshot)
{
    ReplaceFacts(EFactScope::Writer, Writer, Snapshot);
}

void UWorldStateSubsystem::RestoreSnapshot(FGuid Writer, const TMap<FGameplayTag, int32>& Snapshot)
{
    ReplaceFacts(EFactScope::WriterAndShared, Writer, Snapshot);
}

bool UWorldStateSubsystem::ReplaceFacts(EFactScope Scope, FGuid Writer, const TMap<FGameplayTag, int32>& Snapshot, FString* Reason)
{
    const bool bWriter = Scope == EFactScope::Writer || Scope == EFactScope::WriterAndShared;
    if (bWriter && (!Writer.IsValid() || !Projections.FindKey(Writer))) return false;
    if (Scope == EFactScope::Full)
    {
        if (!PendingProjections.IsEmpty())
        {
            if (Reason) *Reason = TEXT("Busy. A reserved writer has an open batch.");
            return false;
        }
        // Counts cannot recreate a running owner. Check both directions, including absent vs zero.
        auto Agrees = [&](const auto& From, const auto& To)
        {
            for (const auto& Pair : From)
            {
                const int32* Count = To.Find(Pair.Key);
                if (Count && *Count == Pair.Value) continue;
                if (!WriterFor(Pair.Key).IsValid()) continue;
                if (Reason) *Reason = FString::Printf(TEXT("Reserved fact '%s' differs from its owner."), *Pair.Key.ToString());
                return false;
            }
            return true;
        };
        if (!Agrees(WorldFacts, Snapshot) || !Agrees(Snapshot, WorldFacts)) return false;
    }

    // A validated full replacement already agrees with all reserved owners. Only the
    // shared generation changes. Session restore can additionally write its own projection.
    const bool bShared = Scope != EFactScope::Writer;
    auto Owns = [&](FGameplayTag Tag)
    {
        const auto Owner = WriterFor(Tag);
        return Owner.IsValid() ? bWriter && Owner == Writer : bShared;
    };
    auto Candidate = WorldFacts;
    for (auto It = Candidate.CreateIterator(); It; ++It)
        if (Owns(It.Key())) It.RemoveCurrent();
    for (const auto& Pair : Snapshot)
        if (Owns(Pair.Key)) Candidate.Add(Pair.Key, Pair.Value);
    if (bShared) ++ProjectionGenerations.FindOrAdd(FGuid{});
    if (bWriter)
    {
        ++ProjectionGenerations.FindOrAdd(Writer);
        PendingProjections.Remove(Writer);
    }
    WorldFacts = MoveTemp(Candidate);
    OnAnyFactChanged.Broadcast();
    return true;
}

// Alternative for a writer-only API: keep shared import separate and let the session
// coordinator restore each projection with its history. A null key must never silently
// turn a request for a complete snapshot into this narrower operation.
// void UWorldStateSubsystem::RestoreProjection(FGuid Writer, const TMap<FGameplayTag, int32>& Snapshot)
// {
// 	if (Writer.IsValid()) ReplaceFacts(Writer, Snapshot, false);
// }
//
// void UWorldStateSubsystem::RestoreSnapshot(FGuid Writer, const TMap<FGameplayTag, int32>& Snapshot)
// {
// 	if (Writer.IsValid()) ReplaceFacts(Writer, Snapshot, true);
// }
//
// void UWorldStateSubsystem::ReplaceFacts(FGuid Writer, const TMap<FGameplayTag, int32>& Snapshot, bool bIncludeShared)
// {
// 	if (Writer.IsValid() && !Projections.FindKey(Writer)) return;
// 	auto Owns = [&](FGameplayTag Tag)
// 	{
// 		const auto Owner = WriterFor(Tag);
// 		return Owner == Writer || (bIncludeShared && !Owner.IsValid());
// 	};
// 	auto Candidate = WorldFacts;
// 	for (auto It = Candidate.CreateIterator(); It; ++It)
// 		if (Owns(It.Key())) It.RemoveCurrent();
// 	for (const auto& Pair : Snapshot)
// 		if (Owns(Pair.Key)) Candidate.Add(Pair.Key, Pair.Value);
// 	++ProjectionGenerations.FindOrAdd(Writer);
// 	if (Writer.IsValid() && bIncludeShared) ++ProjectionGenerations.FindOrAdd(FGuid{});
// 	PendingProjections.Remove(Writer);
// 	WorldFacts = MoveTemp(Candidate);
// 	OnAnyFactChanged.Broadcast();
// }

void UWorldStateSubsystem::PublishFact(USignalSubsystem& Signals, FGameplayTag Tag, bool Added)
{
	const auto Writer = WriterFor(Tag);
	const auto Generation = ProjectionGenerations.FindRef(Writer);
	if (Added) for (auto& Replay : PublishedDuringReplay) Replay.Add(Tag);
	const auto Payload = Added ? FInstancedStruct::Make<FWorldStateFactAddedEvent>(Tag)
		: FInstancedStruct::Make<FWorldStateFactRemovedEvent>(Tag);
	Signals.DispatchOnChannels({Tag}, Payload, false,
		[this, Writer, Generation] { return ProjectionGenerations.FindRef(Writer) == Generation; });
}

void UWorldStateSubsystem::CommitProjection(FGuid Writer, const TArray<FGameplayTag>& Tags, int32 Delta)
{
	if (!Writer.IsValid() || !Delta) return;
	for (const auto Tag : Tags)
		if (WriterFor(Tag) != Writer) return;

	// Commit all perspectives before the first callback. A nested change can
	// supersede a notification, but cannot leave a partially installed alias.
	const auto Generation = ProjectionGenerations.FindRef(Writer);
	FPendingProjection Immediate;
	auto* Batch = PendingProjections.Find(Writer);
	auto& Changes = Batch ? *Batch : Immediate;
	for (const auto Tag : Tags)
	{
		const int32 Before = WorldFacts.FindRef(Tag);
		const int32 After = FMath::Max(0, Before + Delta);
		if (Before == After) continue;
		Changes.bChanged = true;
		if (After) WorldFacts.Add(Tag, After);
		else WorldFacts.Remove(Tag);
		if ((Before == 0) != (After == 0) && !Changes.Before.Contains(Tag))
		{
			Changes.Before.Add(Tag, Before > 0);
			Changes.Order.Add(Tag);
		}
	}
	if (!Batch) PublishProjection(Writer, Changes, Generation);
}

UWorldStateSubsystem::FProjectionBatch::FProjectionBatch(UWorldStateSubsystem* Owner, FGuid Key)
{
	if (!Owner || !Key.IsValid() || !Owner->Projections.FindKey(Key)) return;
	State = Owner;
	Writer = Key;
	Generation = State->ProjectionGenerations.FindRef(Writer);
	++State->PendingProjections.FindOrAdd(Writer).Depth;
}

UWorldStateSubsystem::FProjectionBatch::~FProjectionBatch()
{
	Finish();
}

void UWorldStateSubsystem::FProjectionBatch::Finish()
{
	auto* Owner = State;
	State = nullptr;
	if (!Owner || Generation != Owner->ProjectionGenerations.FindRef(Writer)) return;
	auto* Batch = Owner->PendingProjections.Find(Writer);
	if (!Batch || --Batch->Depth != 0) return;
	auto Changes = MoveTemp(*Batch);
	Owner->PendingProjections.Remove(Writer);
	Owner->PublishProjection(Writer, Changes, Generation);
}

void UWorldStateSubsystem::PublishProjection(FGuid Writer, const FPendingProjection& Pending, uint64 Generation)
{
	if (!Pending.bChanged) return;
	if (auto* Signals = GetGameInstance()->GetSubsystem<USignalSubsystem>())
	{
		for (const auto Tag : Pending.Order)
		{
			if (Generation != ProjectionGenerations.FindRef(Writer)) return;
			if (HasFact(Tag) == Pending.Before.FindChecked(Tag)) continue;
			if (HasFact(Tag))
			{

				PublishFact(*Signals, Tag, true);
			}
			else PublishFact(*Signals, Tag, false);
		}
	}
	if (Generation == ProjectionGenerations.FindRef(Writer)) OnAnyFactChanged.Broadcast();
}

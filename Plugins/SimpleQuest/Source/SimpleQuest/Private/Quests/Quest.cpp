// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/Quest.h"

void UQuest::ResetTransientState()
{
	Super::ResetTransientState();
	PendingEntryActivations.Reset();
	ResolvedByEvents.Reset();
}

void UQuest::EndRun()
{
	Super::EndRun();
	PendingEntryActivations.Reset();
	ResolvedByEvents.Reset();
}

void UQuest::CollectEntryTargets(FGameplayTag Outcome, FName Source, TArray<FName>& ActivateTargets, TArray<FName>& DeactivateTargets) const
{
	const auto Collect = [&](FName Key)
	{
		const auto* Routes = EntryStepTagsByPath.Find(Key);
		if (!Routes) return;
		for (const FQuestEntryDestination& Entry : Routes->Destinations)
		{
			if (Entry.SourceFilter != Source) continue;
			TArray<FName>& Targets = Entry.bDeactivate ? DeactivateTargets : ActivateTargets;
			Targets.AddUnique(Entry.DestTag);
		}
	};

	if (Outcome.IsValid()) Collect(Outcome.GetTagName());
	if (!Source.IsNone()) Collect(NAME_None);
}

TArray<FGameplayTag> UQuest::GetReachableStepsForEntry(FGameplayTag Outcome, FName Source) const
{
	if (ReachableStepsByEntryTarget.IsEmpty())
	{
		// Assets compiled before per-target reachability was recorded keep their existing behavior.
		const auto* Reachable = ReachableStepsByActivatePin.Find(Outcome.GetTagName());
		if (!Reachable) Reachable = ReachableStepsByActivatePin.Find(NAME_None);
		return Reachable ? Reachable->StepTags : TArray<FGameplayTag>();
	}

	TArray<FName> Targets = EntryStepTags;
	TArray<FName> DeactivateTargets;
	CollectEntryTargets(Outcome, Source, Targets, DeactivateTargets);
	TArray<FGameplayTag> Steps;
	for (FName Target : Targets)
	{
		if (const auto* Reachable = ReachableStepsByEntryTarget.Find(Target))
		{
			for (FGameplayTag Step : Reachable->StepTags) Steps.AddUnique(Step);
		}
	}
	return Steps;
}

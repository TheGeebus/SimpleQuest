// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Nodes/QuestlineNode_Entry.h"
#include "Quests/QuestlineGraph.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Framework/Notifications/NotificationManager.h"
#include "Utilities/SimpleQuestEditorUtils.h"
#include "Utilities/QuestlineGraphTraversalPolicy.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Nodes/QuestlineNode_ContentBase.h"
#include "SimpleQuestLog.h"
#include "Utilities/QuestTagComposer.h"


/*------------------------------------------------------------------------------------------------*
 * Helpers
 *------------------------------------------------------------------------------------------------*/

/**
 * Builds the disambiguated display/pin name for an exposed spec, given all exposed specs on the same Entry node.
 * Graded: bare outcome name when unique; source-qualified when the outcome appears on multiple specs; cross-asset-qualified
 * when the source label also collides across different parent assets. The returned name is used BOTH as the internal
 * FName for the pin and as its human-readable label - runtime routing uses the FName form.
 */
FName UQuestlineNode_Entry::BuildDisambiguatedPinName(const FIncomingSignalPinSpec& Spec, const TArray<FIncomingSignalPinSpec>& AllSpecs)
{
	/**
	 * Two spec shapes produce pins: specific-outcome-from-source (Outcome valid) and any-outcome-from-source (Outcome invalid,
	 * SourceNodeGuid valid). Specific specs use graded disambiguation (bare outcome → source-qualified → cross-asset). Any-outcome
	 * specs always source-qualify because "Any" alone carries no information about which parent triggered entry.
	 */
	const bool bIsAnyOutcome = !Spec.Outcome.IsValid();
	const FString SourceLabel = Spec.CachedSourceLabel.IsEmpty() ? TEXT("Unknown") : Spec.CachedSourceLabel;

	if (bIsAnyOutcome)
	{
		// Source-qualified "Any (Label)" as the base form. Upgrade to cross-asset when two any-outcome specs share source label.
		bool bSourceLabelCollides = false;
		for (const FIncomingSignalPinSpec& Other : AllSpecs)
		{
			if (&Other == &Spec) continue;
			if (!Other.bExposed) continue;
			if (Other.Outcome.IsValid()) continue; // only compare to other any-outcome specs
			const FString OtherLabel = Other.CachedSourceLabel.IsEmpty() ? TEXT("Unknown") : Other.CachedSourceLabel;
			if (OtherLabel == SourceLabel && Other.ParentAsset != Spec.ParentAsset) { bSourceLabelCollides = true; break; }
		}
		if (!bSourceLabelCollides) return FName(*FString::Printf(TEXT("Any (%s)"), *SourceLabel));
		const FString AssetLabel = Spec.ParentAsset.IsNull() ? TEXT("Local") : Spec.ParentAsset.GetAssetName();
		return FName(*FString::Printf(TEXT("Any (%s / %s)"), *SourceLabel, *AssetLabel));
	}

	// Specific-outcome path (existing graded disambiguation).
	const FName OutcomeName = Spec.Outcome.GetTagName();
	const FString OutcomeLeaf = FQuestTagComposer::GetLeafSegment(OutcomeName);

	TArray<const FIncomingSignalPinSpec*> Siblings;
	for (const FIncomingSignalPinSpec& Other : AllSpecs)
	{
		if (&Other == &Spec) continue;
		if (!Other.bExposed) continue;
		if (Other.Outcome != Spec.Outcome) continue;
		Siblings.Add(&Other);
	}

	if (Siblings.Num() == 0) return FName(*OutcomeLeaf);

	const FString Qualified = FString::Printf(TEXT("%s (%s)"), *OutcomeLeaf, *SourceLabel);

	bool bSourceLabelCollides = false;
	for (const FIncomingSignalPinSpec* Sibling : Siblings)
	{
		const FString SiblingLabel = Sibling->CachedSourceLabel.IsEmpty() ? TEXT("Unknown") : Sibling->CachedSourceLabel;
		if (SiblingLabel == SourceLabel) { bSourceLabelCollides = true; break; }
	}

	if (!bSourceLabelCollides) return FName(*Qualified);

	const FString AssetLabel = Spec.ParentAsset.IsNull() ? TEXT("Local") : Spec.ParentAsset.GetAssetName();
	return FName(*FString::Printf(TEXT("%s (%s / %s)"), *OutcomeLeaf, *SourceLabel, *AssetLabel));
}

/*------------------------------------------------------------------------------------------------*
 * End helper section
 *------------------------------------------------------------------------------------------------*/

void UQuestlineNode_Entry::AllocateDefaultPins()
{
	/**
	 * One pin per exposed spec. Specific-outcome specs have valid Outcome; any-outcome-from-source specs have invalid Outcome
	 * but valid SourceNodeGuid. Both valid states generate pins - only drop specs with invalid source identity.
	 */
	TArray<FName> OutcomeNames = GetSignalPinNames();
	OutcomeNames.Remove(NAME_None);
	FSimpleQuestEditorUtilities::SortPinNamesAlphabetical(OutcomeNames);
	for (const FName& Name : OutcomeNames)
	{
		CreatePin(EGPD_Output, TEXT("QuestOutcome"), Name);
	}

	// Per-graph unconditional entry pin. Distinct from content nodes' "Any Outcome" sentinel - this represents "the graph was
	// entered," not "this node completed with any outcome." Name chosen to reflect graph-level semantics.
	CreatePin(EGPD_Output, TEXT("QuestActivation"), TEXT("Entered"));

	// Deactivation - fires when the parent Quest node is deactivated.
	if (bShowDeactivationPins)
	{
		CreatePin(EGPD_Output, TEXT("QuestDeactivated"), TEXT("Deactivated"));
	}
}

void UQuestlineNode_Entry::PostLoad()
{
	Super::PostLoad();

	/**
	 * Migration - rename "Any Outcome" to "Entered" on the per-graph unconditional sentinel pin (Session 22 rename).
	 * Preserves wiring because we mutate the existing pin in place rather than reconstructing.
	 */
	int32 RenamedSentinelCount = 0;
	for (UEdGraphPin* Pin : Pins)
	{
		if (Pin && Pin->Direction == EGPD_Output
			&& Pin->PinType.PinCategory == TEXT("QuestActivation")
			&& Pin->PinName == TEXT("Any Outcome"))
		{
			Pin->PinName = TEXT("Entered");
			++RenamedSentinelCount;
		}
	}
	if (RenamedSentinelCount > 0)
	{
		UE_LOG(LogSimpleQuest, Log,
			TEXT("UQuestlineNode_Entry::PostLoad: migrated '%s' - %d 'Any Outcome' pin(s) renamed to 'Entered'."),
			*GetName(), RenamedSentinelCount);
	}

	/**
	 * Scrub unqualified specs - invalid state in the post-legacy-removal model. Only present on assets authored during
	 * Session 19 or earlier; a warning surfaces them so the designer knows to re-run Import.
	 */
	int32 RemovedCount = 0;
	for (int32 i = IncomingSignals.Num() - 1; i >= 0; --i)
	{
		if (!IncomingSignals[i].SourceNodeGuid.IsValid()) { IncomingSignals.RemoveAt(i); ++RemovedCount; }
	}

	if (RemovedCount > 0)
	{
		UE_LOG(LogSimpleQuest, Warning,
			TEXT("UQuestlineNode_Entry::PostLoad: scrubbed %d unqualified incoming-signal spec(s) on %s. Re-run Import to populate source-qualified specs."),
			RemovedCount, *GetName());
	}

	RefreshOutcomePins();
}

TArray<FName> UQuestlineNode_Entry::GetSignalPinNames() const
{
	TArray<FName> Names;
	for (const FIncomingSignalPinSpec& Spec : IncomingSignals)
	{
		Names.Add(Spec.bExposed && Spec.SourceNodeGuid.IsValid() ? BuildDisambiguatedPinName(Spec, IncomingSignals) : NAME_None);
	}
	return Names;
}

const FIncomingSignalPinSpec* UQuestlineNode_Entry::FindSignalForPin(const UEdGraphPin* Pin) const
{
	if (!Pin || !IsIncomingSignalPin(Pin)) return nullptr;
	const int32 Index = GetSignalPinNames().IndexOfByKey(Pin->PinName);
	return Index == INDEX_NONE ? nullptr : &IncomingSignals[Index];
}

void UQuestlineNode_Entry::RefreshOutcomePins(const TArray<FName>& PreviousNames)
{
	const TArray<FName> Names = GetSignalPinNames();

	// Every signal's pin is found before any is renamed, because a signal can take over the name another one had
	TArray<UEdGraphPin*> SignalPins;
	for (int32 i = 0; i < Names.Num(); ++i)
	{
		const bool bHadPin = !Names[i].IsNone() && PreviousNames.IsValidIndex(i) && !PreviousNames[i].IsNone();
		SignalPins.Add(bHadPin ? FindPin(PreviousNames[i], EGPD_Output) : nullptr);
	}
	for (int32 i = 0; i < Names.Num(); ++i)
	{
		if (!SignalPins[i] || SignalPins[i]->PinName == Names[i]) continue;

		// The pin of a signal that's gone can still have the name. It's about to go stale, so it's the one that gives way.
		UEdGraphPin* Leftover = FindPin(Names[i], EGPD_Output);
		if (Leftover && !SignalPins.Contains(Leftover)) { Leftover->PinName = CreateUniquePinName(Names[i]); }

		UE_LOG(LogSimpleQuest, Verbose, TEXT("Start node '%s': pin '%s' is now '%s', with the same wires."),
			*GetPathName(), *SignalPins[i]->PinName.ToString(), *Names[i].ToString());
		SignalPins[i]->PinName = Names[i];
	}

	TArray<FName> DesiredNames = Names;
	DesiredNames.Remove(NAME_None);
	FSimpleQuestEditorUtilities::SortPinNamesAlphabetical(DesiredNames);
	SyncPinsByCategory(EGPD_Output, TEXT("QuestOutcome"), DesiredNames, {});
}

void UQuestlineNode_Entry::SyncDeactivationPin()
{
	// SyncPinsByCategory records the node for undo and redraws the graph, both only when the pin actually changes
	const TArray<FName> DeactivatedOut = bShowDeactivationPins ? TArray<FName>{ TEXT("Deactivated") } : TArray<FName>();
	SyncPinsByCategory(EGPD_Output, TEXT("QuestDeactivated"), DeactivatedOut);
}

void UQuestlineNode_Entry::PreEditChange(FProperty* PropertyAboutToChange)
{
	Super::PreEditChange(PropertyAboutToChange);
	PinNamesBeforeEdit = GetSignalPinNames();
}

void UQuestlineNode_Entry::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// Use member-property name so edits to fields inside IncomingSignals[N] (e.g., bExposed toggle) register as IncomingSignals
	// changes. GetPropertyName() returns the innermost field name, which would miss nested-struct edits.
	const FName MemberName = PropertyChangedEvent.MemberProperty ? PropertyChangedEvent.MemberProperty->GetFName() : NAME_None;
	
	if (MemberName == GET_MEMBER_NAME_CHECKED(UQuestlineNode_Entry, IncomingSignals))
	{
		RefreshOutcomePins(PinNamesBeforeEdit);
	}
	
	if (PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UQuestlineNode_Entry, bShowDeactivationPins))
	{
		SyncDeactivationPin();
	}
}

void UQuestlineNode_Entry::GetNodeContextMenuActions(UToolMenu* Menu, UGraphNodeContextMenuContext* Context) const
{
	Super::GetNodeContextMenuActions(Menu, Context);

	/**
	 * Two context surfaces: when right-clicking a spec pin, offer Remove Incoming Pin (disabled if wired). When right-clicking
	 * the node body, offer Import Outcome Pins (existing) and Clear Unused Incoming Pins. The pin surface is gated on
	 * IsIncomingSignalPin so the Entered sentinel and Deactivated pin don't expose a Remove action.
	 */
	if (Context->Pin && IsIncomingSignalPin(Context->Pin))
	{
		const UEdGraphPin* Pin = Context->Pin;
		FToolMenuSection& Section = Menu->AddSection(TEXT("EntryNodePin"), NSLOCTEXT("SimpleQuestEditor", "EntryNodePinSection", "Start Pin"));
		Section.AddMenuEntry(
			TEXT("RemoveIncomingPin"),
			NSLOCTEXT("SimpleQuestEditor", "RemoveIncomingPin_Label", "Remove Incoming Pin"),
			NSLOCTEXT("SimpleQuestEditor", "RemoveIncomingPin_Tooltip",
				"Unexpose this incoming signal pin. The underlying spec is kept so re-running Import can re-expose it. Disabled when the pin is wired."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda([NodePtr = const_cast<UQuestlineNode_Entry*>(this), PinName = Pin->PinName]()
				{
					NodePtr->RemoveIncomingPinByName(PinName);
				}),
				FCanExecuteAction::CreateLambda([Pin]()
				{
					return Pin && Pin->LinkedTo.Num() == 0;
				}))
		);
		return;
	}

	// Node-body context - Import and Clear Unused.
	FToolMenuSection& Section = Menu->AddSection(TEXT("EntryNode"), NSLOCTEXT("SimpleQuestEditor", "EntryNodeSection", "Start"));

	Section.AddMenuEntry(
		TEXT("ImportOutcomePins"),
		NSLOCTEXT("SimpleQuestEditor", "ImportOutcomePins_Label", "Import Outcome Pins"),
		NSLOCTEXT("SimpleQuestEditor", "ImportOutcomePins_Tooltip",
			"Scan parent graphs for outcome tags and import them as incoming outcome pins"),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([NodePtr = const_cast<UQuestlineNode_Entry*>(this)]()
		{
			NodePtr->ImportOutcomePinsFromParentAndNotify();
		}))
	);

	Section.AddMenuEntry(
		TEXT("ClearUnusedIncomingPins"),
		NSLOCTEXT("SimpleQuestEditor", "ClearUnusedIncomingPins_Label", "Clear Unused Incoming Pins"),
		NSLOCTEXT("SimpleQuestEditor", "ClearUnusedIncomingPins_Tooltip",
			"Unexpose every incoming signal pin that has no downstream wiring. Spec entries are kept - re-run Import to re-expose them."),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([NodePtr = const_cast<UQuestlineNode_Entry*>(this)]()
		{
			NodePtr->ClearUnusedIncomingPins();
		}))
	);
}

TArray<FIncomingSignalPinSpec> UQuestlineNode_Entry::FindSignalsWiredIn() const
{
	TArray<FIncomingSignalPinSpec> Signals;
	if (!GetGraph()) return Signals;

	/**
	 * Determine our own asset so we can mark cross-asset sources. ParentAsset on a spec stays empty when the source
	 * pin lives in the same asset as this Entry.
	 */
	const UQuestlineGraph* OwnAsset = FQuestlineGraphTraversalPolicy::ResolveContainingAsset(GetGraph());

	// Walk parent assets for outcome pins routing into this Entry.
	FQuestlineGraphTraversalPolicy TraversalPolicy;
	TSet<FQuestEffectiveSource> ReachingSources;
	TraversalPolicy.CollectEntryReachingSources(GetGraph(), ReachingSources);

	for (const FQuestEffectiveSource& Source : ReachingSources)
	{
		if (!Source.Pin) continue;
		if (Source.Pin->PinName.IsNone()) continue;

		/**
		 * Two accepted source-pin shapes: QuestOutcome (specific outcome from a parent node) and QuestActivation with pin name
		 * "Any Outcome" (unconditional source - any-outcome-from-this-parent spec). Entry "Entered" pins never appear here -
		 * the walker scopes to parent graphs and doesn't descend into child graphs' own Entry pins.
		 */
		FGameplayTag Outcome;
		if (Source.Pin->PinType.PinCategory == TEXT("QuestOutcome"))
		{
			Outcome = FGameplayTag::RequestGameplayTag(Source.Pin->PinName, /*bErrorIfNotFound=*/ false);
			if (!Outcome.IsValid()) continue;
		}
		else if (Source.Pin->PinType.PinCategory == TEXT("QuestActivation") && Source.Pin->PinName == TEXT("Any Outcome"))
		{
			// Leave Outcome invalid - marks this as an any-outcome-from-source spec.
		}
		else
		{
			continue;
		}

		const UQuestlineNode_ContentBase* ContentNode = Cast<UQuestlineNode_ContentBase>(Source.Pin->GetOwningNode());
		if (!ContentNode) continue;

		const FGuid SourceGuid = ContentNode->QuestGuid;
		if (!SourceGuid.IsValid()) continue;

		FIncomingSignalPinSpec& Signal = Signals.Emplace_GetRef();
		Signal.SourceNodeGuid = SourceGuid;
		Signal.Outcome = Outcome;
		Signal.ParentAsset = (Source.Asset && Source.Asset != OwnAsset) ? FSoftObjectPath(Source.Asset) : FSoftObjectPath();
		Signal.CachedSourceLabel = ContentNode->NodeLabel.ToString();
	}
	return Signals;
}

FStartNodeRefreshResult UQuestlineNode_Entry::ImportOutcomePinsFromParent()
{
	const TArray<FIncomingSignalPinSpec> Targets = FindSignalsWiredIn();

	// Decide per-target action: re-enable existing, refresh label on existing, or append new.
	TArray<int32> IndicesToReEnable;
	TArray<int32> IndicesToRefreshLabel;
	TArray<FIncomingSignalPinSpec> SpecsToAdd;
	for (const FIncomingSignalPinSpec& Target : Targets)
	{
		const int32 MatchIndex = IncomingSignals.IndexOfByPredicate([&Target](const FIncomingSignalPinSpec& Spec) { return Spec.IsSameSignal(Target); });
		if (MatchIndex == INDEX_NONE) { SpecsToAdd.Add(Target); continue; }

		if (!IncomingSignals[MatchIndex].bExposed) IndicesToReEnable.Add(MatchIndex);
		if (IncomingSignals[MatchIndex].CachedSourceLabel != Target.CachedSourceLabel) IndicesToRefreshLabel.Add(MatchIndex);
	}

	// Stale pruning: exposed specs that are no longer wired in.
	TArray<int32> StaleIndices;
	for (int32 i = 0; i < IncomingSignals.Num(); ++i)
	{
		const FIncomingSignalPinSpec& Spec = IncomingSignals[i];
		if (!Spec.bExposed) continue;
		if (!Targets.ContainsByPredicate([&Spec](const FIncomingSignalPinSpec& Target) { return Target.IsSameSignal(Spec); })) StaleIndices.Add(i);
	}

	const bool bWouldImport       = SpecsToAdd.Num() > 0 || IndicesToReEnable.Num() > 0;
	const bool bWouldPrune        = StaleIndices.Num() > 0;
	const bool bWouldRefreshLabel = IndicesToRefreshLabel.Num() > 0;
	if (!bWouldImport && !bWouldPrune && !bWouldRefreshLabel) return FStartNodeRefreshResult();   // nothing to change, so no transaction

	const FScopedTransaction Transaction(NSLOCTEXT("SimpleQuestEditor", "ImportOutcomePins_Undo", "Import Outcome Pins"));
	Modify();
	const TArray<FName> PreviousNames = GetSignalPinNames();

	for (int32 i = StaleIndices.Num() - 1; i >= 0; --i) IncomingSignals[StaleIndices[i]].bExposed = false;
	for (int32 Index : IndicesToReEnable) IncomingSignals[Index].bExposed = true;
	for (int32 Index : IndicesToRefreshLabel)
	{
		// Refresh label from the matching target.
		for (const FIncomingSignalPinSpec& Target : Targets)
		{
			if (Target.IsSameSignal(IncomingSignals[Index])) { IncomingSignals[Index].CachedSourceLabel = Target.CachedSourceLabel; break; }
		}
	}
	for (const FIncomingSignalPinSpec& Target : SpecsToAdd)
	{
		IncomingSignals.Add_GetRef(Target).bExposed = true;
	}

	const int32 ImportedCount = SpecsToAdd.Num() + IndicesToReEnable.Num();

	if (ImportedCount > 0 || StaleIndices.Num() > 0 || IndicesToRefreshLabel.Num() > 0) RefreshOutcomePins(PreviousNames);

	FStartNodeRefreshResult Result;
	Result.Imported = ImportedCount;
	Result.MarkedStale = StaleIndices.Num();
	Result.Relabeled = IndicesToRefreshLabel.Num();
	return Result;
}

void UQuestlineNode_Entry::ImportOutcomePinsFromParentAndNotify()
{
	const FStartNodeRefreshResult Did = ImportOutcomePinsFromParent();

	// Four-way toast matrix, and a fifth message when nothing changed. Label-refresh alone falls through to a dedicated message.
	FText Message;
	float Duration = 3.0f;
	if (Did.Imported > 0 && Did.MarkedStale > 0)
	{
		Message = FText::Format(
			NSLOCTEXT("SimpleQuestEditor", "ImportedAndPrunedOutcomes", "Imported {0} outcome pin(s); flagged {1} stale pin(s) for cleanup"),
			FText::AsNumber(Did.Imported), FText::AsNumber(Did.MarkedStale));
		Duration = 3.5f;
	}
	else if (Did.Imported > 0)
	{
		Message = FText::Format(
			NSLOCTEXT("SimpleQuestEditor", "ImportedOutcomes", "Imported {0} outcome pin(s)"),
			FText::AsNumber(Did.Imported));
	}
	else if (Did.MarkedStale > 0)
	{
		Message = FText::Format(
			NSLOCTEXT("SimpleQuestEditor", "PrunedOutcomes", "Flagged {0} stale pin(s) for cleanup; no new outcomes to import"),
			FText::AsNumber(Did.MarkedStale));
	}
	else if (Did.Relabeled > 0)
	{
		Message = FText::Format(
			NSLOCTEXT("SimpleQuestEditor", "RefreshedSourceLabels", "Refreshed source labels for {0} spec(s)"),
			FText::AsNumber(Did.Relabeled));
	}
	else
	{
		Message = NSLOCTEXT("SimpleQuestEditor", "NoParentOutcomes", "No outcome tags are routed into this graph's parent Activate pin");
	}

	FNotificationInfo Info(Message);
	Info.ExpireDuration = Duration;
	FSlateNotificationManager::Get().AddNotification(Info);
}

void UQuestlineNode_Entry::FollowCopiedSources(const TMap<FGuid, const UQuestlineNode_ContentBase*>& CopyByOriginal)
{
	const auto WasCopied = [&CopyByOriginal](const FIncomingSignalPinSpec& Spec) { return CopyByOriginal.Contains(Spec.SourceNodeGuid); };
	if (!IncomingSignals.ContainsByPredicate(WasCopied)) return;

	Modify();
	const TArray<FName> PreviousNames = GetSignalPinNames();

	int32 FollowedCount = 0;
	for (FIncomingSignalPinSpec& Spec : IncomingSignals)
	{
		if (const UQuestlineNode_ContentBase* Copy = CopyByOriginal.FindRef(Spec.SourceNodeGuid))
		{
			Spec.SourceNodeGuid = Copy->QuestGuid;
			Spec.CachedSourceLabel = Copy->NodeLabel.ToString();
			++FollowedCount;
		}
	}

	// A copy can have a new label, and some pins carry their source's label in their name
	RefreshOutcomePins(PreviousNames);

	UE_LOG(LogSimpleQuest, Verbose, TEXT("Entry node '%s': %d of %d incoming signal(s) now come from the copied source."),
		*GetPathName(), FollowedCount, IncomingSignals.Num());
}

bool UQuestlineNode_Entry::IsIncomingSignalPin(const UEdGraphPin* Pin)
{
	return Pin
		&& Pin->Direction == EGPD_Output
		&& Pin->PinType.PinCategory == TEXT("QuestOutcome");
}

void UQuestlineNode_Entry::RemoveIncomingPinByName(FName PinName)
{
	UEdGraphPin* Pin = FindPin(PinName, EGPD_Output);
	if (!Pin) return;

	const FScopedTransaction Transaction(NSLOCTEXT("SimpleQuestEditor", "RemoveIncomingPin_Undo", "Remove Incoming Pin"));
	Modify();

	/**
	 * Two-path resolution: if the pin corresponds to an exposed spec (by recomputed disambiguated name), flip bExposed and let
	 * RefreshOutcomePins remove the pin cleanly. If no spec matches, this is an orphan pin left from a prior data-shape change -
	 * remove it directly so the designer can recover a tidy node.
	 */
	int32 MatchIndex = INDEX_NONE;
	for (int32 i = 0; i < IncomingSignals.Num(); ++i)
	{
		const FIncomingSignalPinSpec& Spec = IncomingSignals[i];
		if (!Spec.bExposed) continue;
		if (!Spec.SourceNodeGuid.IsValid()) continue;
		if (BuildDisambiguatedPinName(Spec, IncomingSignals) == PinName)
		{
			MatchIndex = i;
			break;
		}
	}

	if (MatchIndex != INDEX_NONE)
	{
		const TArray<FName> PreviousNames = GetSignalPinNames();
		IncomingSignals[MatchIndex].bExposed = false;
		RefreshOutcomePins(PreviousNames);
	}
	else
	{
		Pin->BreakAllPinLinks();
		RemovePin(Pin);
	}

	if (UEdGraph* Graph = GetGraph()) Graph->NotifyGraphChanged();
}

void UQuestlineNode_Entry::ClearUnusedIncomingPins()
{
	TArray<int32> UnusedIndices;
	for (int32 i = 0; i < IncomingSignals.Num(); ++i)
	{
		const FIncomingSignalPinSpec& Spec = IncomingSignals[i];
		if (!Spec.bExposed) continue;
		if (!Spec.SourceNodeGuid.IsValid()) continue;

		const FName PinName = BuildDisambiguatedPinName(Spec, IncomingSignals);
		const UEdGraphPin* Pin = FindPin(PinName, EGPD_Output);
		if (!Pin) continue;
		if (Pin->LinkedTo.Num() > 0) continue;

		UnusedIndices.Add(i);
	}

	if (UnusedIndices.Num() == 0)
	{
		FNotificationInfo Info(NSLOCTEXT("SimpleQuestEditor", "NoUnusedIncomingPins",
			"No unused incoming pins to clear - every exposed pin has downstream wiring."));
		Info.ExpireDuration = 3.0f;
		FSlateNotificationManager::Get().AddNotification(Info);
		return;
	}

	const FScopedTransaction Transaction(NSLOCTEXT("SimpleQuestEditor", "ClearUnusedIncomingPins_Undo", "Clear Unused Incoming Pins"));
	Modify();
	const TArray<FName> PreviousNames = GetSignalPinNames();
	for (int32 Index : UnusedIndices) IncomingSignals[Index].bExposed = false;
	RefreshOutcomePins(PreviousNames);

	if (UEdGraph* Graph = GetGraph()) Graph->NotifyGraphChanged();

	FNotificationInfo Info(FText::Format(
		NSLOCTEXT("SimpleQuestEditor", "ClearedUnusedIncomingPins", "Cleared {0} unused incoming pin(s)"),
		FText::AsNumber(UnusedIndices.Num())));
	Info.ExpireDuration = 3.0f;
	FSlateNotificationManager::Get().AddNotification(Info);
}

FText UQuestlineNode_Entry::GetNodeTitle(ENodeTitleType::Type TitleType) const
{
	return NSLOCTEXT("SimpleQuestEditor", "EntryNodeTitle", "Start");
}

FLinearColor UQuestlineNode_Entry::GetNodeTitleColor() const
{
	return SQ_ED_NODE_ENTRY;
}


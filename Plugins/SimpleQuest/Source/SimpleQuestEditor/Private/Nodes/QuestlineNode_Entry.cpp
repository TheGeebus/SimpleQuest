// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Nodes/QuestlineNode_Entry.h"
#include "ISimpleQuestEditorModule.h"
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
 * FName for the pin and as its human-readable label — runtime routing uses the FName form.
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
	RefreshOutcomePins();

	// Per-graph unconditional entry pin. Distinct from content nodes' "Any Outcome" sentinel — this represents "the graph was
	// entered," not "this node completed with any outcome." Name chosen to reflect graph-level semantics.
	CreatePin(EGPD_Output, TEXT("QuestActivation"), TEXT("Entered"));

	// Deactivation — fires when the parent Quest node is deactivated.
	if (bShowDeactivationPins)
	{
		CreatePin(EGPD_Output, TEXT("QuestDeactivated"), TEXT("Deactivated"));
	}
}

void UQuestlineNode_Entry::PostLoad()
{
	Super::PostLoad();

	/**
	 * Migration — rename "Any Outcome" to "Entered" on the per-graph unconditional sentinel pin (Session 22 rename).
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
			TEXT("UQuestlineNode_Entry::PostLoad: migrated '%s' — %d 'Any Outcome' pin(s) renamed to 'Entered'."),
			*GetName(), RenamedSentinelCount);
	}

	/**
	 * Scrub unqualified specs — invalid state in the post-legacy-removal model. Only present on assets authored during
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

	BindLegacyOutcomePins();
	RefreshOutcomePins();
}

static FGuid MakeSignalPinGuid(const FIncomingSignalPinSpec& Spec, uint64 Seed = 0)
{
	const FString Key = FString::Printf(TEXT("%s|%s|%s"),
		*Spec.ParentAsset.ToString().ToLower(), *Spec.SourceNodeGuid.ToString(EGuidFormats::Digits),
		*Spec.Outcome.GetTagName().ToString().ToLower());
	return FGuid::NewDeterministicGuid(Key, Seed);
}

FGuid UQuestlineNode_Entry::GetSignalPinGuid(const FIncomingSignalPinSpec& Spec)
{
	if (!Spec.ParentAsset.IsNull() && Spec.PersistentPinGuid.IsValid()) return Spec.PersistentPinGuid;
	return MakeSignalPinGuid(Spec);
}

bool UQuestlineNode_Entry::HasConsistentSignalPinOwners(const UQuestlineNode_Entry* Previous) const
{
	TMap<FGuid, const FIncomingSignalPinSpec*> Owners;
	auto Register = [&Owners](const TArray<FIncomingSignalPinSpec>& Specs)
	{
		for (const FIncomingSignalPinSpec& Spec : Specs)
		{
			if (!Spec.SourceNodeGuid.IsValid() || (!Spec.ParentAsset.IsNull() && !Spec.PersistentPinGuid.IsValid()))
				continue; // No persisted claim yet. Refresh allocates it after all existing claims are known.
			const FGuid Guid = GetSignalPinGuid(Spec);
			if (const auto* Owner = Owners.FindRef(Guid))
			{
				if (!Owner->IsSource(Spec.ParentAsset, Spec.SourceNodeGuid, Spec.Outcome))
				{
					return false;
				}
			}
			Owners.Add(Guid, &Spec);
		}
		return true;
	};
	return (!Previous || Register(Previous->IncomingSignals)) && Register(IncomingSignals);
}

void UQuestlineNode_Entry::RefreshOutcomePins()
{
	if (!HasConsistentSignalPinOwners()) return; // Keep the existing wires until the conflict is resolved.

	TSet<FGuid> Reserved;
	for (const FIncomingSignalPinSpec& Spec : IncomingSignals)
	{
		if (Spec.SourceNodeGuid.IsValid() && (Spec.ParentAsset.IsNull() || Spec.PersistentPinGuid.IsValid()))
		{
			Reserved.Add(GetSignalPinGuid(Spec));
		}
	}

	bool bChanged = false;
	auto ModifyPins = [&]
	{
		if (!bChanged) Modify(false);
		bChanged = true;
	};

	TMap<FGuid, FName> Desired;
	TSet<FName> ActiveNames;
	for (FIncomingSignalPinSpec& Spec : IncomingSignals)
	{
		if (!Spec.SourceNodeGuid.IsValid()) continue;
		FGuid Guid = GetSignalPinGuid(Spec);
		if (!Spec.ParentAsset.IsNull() && !Spec.PersistentPinGuid.IsValid())
		{
			// A renamed asset retains its old GUID. A new asset can legitimately reuse its old path and node GUID.
			for (uint64 Seed = 1; Reserved.Contains(Guid); ++Seed)
			{
				Guid = MakeSignalPinGuid(Spec, Seed);
			}
			ModifyPins();
			Spec.PersistentPinGuid = Guid;
			Reserved.Add(Guid);
		}
		if (!Spec.bExposed) continue;
		const FName Name = BuildDisambiguatedPinName(Spec, IncomingSignals);
		Desired.Add(Guid, Name);
		ActiveNames.Add(Name);
	}

	TArray<UEdGraphPin*> Active;
	TArray<UEdGraphPin*> Orphans;
	const auto PreviousPins = Pins;
	for (UEdGraphPin* Pin : PreviousPins)
	{
		if (!IsIncomingSignalPin(Pin)) continue;

		FName Name;
		if (Pin->PersistentGuid.IsValid() && Desired.RemoveAndCopyValue(Pin->PersistentGuid, Name))
		{
			if (Pin->bOrphanedPin || Pin->PinName != Name || !Pin->PinFriendlyName.IsEmpty())
			{
				ModifyPins();
				Pin->PinName = Name;
				Pin->PinFriendlyName = FText();
				Pin->bOrphanedPin = false;
			}
			Active.Add(Pin);
		}
		else if (Pin->LinkedTo.IsEmpty())
		{
			ModifyPins();
			RemovePin(Pin);
		}
		else
		{
			// Retain an inactive wire for this signal. Isolate its name from current outputs and prevent
			// an unresolved legacy pin from being claimed by name on the next load.
			const bool bIsolate = !Pin->PersistentGuid.IsValid() || ActiveNames.Contains(Pin->PinName);
			if (!Pin->bOrphanedPin || bIsolate)
			{
				const FName StaleName(TEXT("Stale Entry Output ") + Pin->PinId.ToString());
				if (!Pin->bOrphanedPin || Pin->PinName != StaleName)
				{
					ModifyPins();
					Pin->bOrphanedPin = true;
					if (bIsolate)
					{
						Pin->PinFriendlyName = GetPinDisplayName(Pin);
						Pin->PinName = StaleName;
					}
				}
			}
			Orphans.Add(Pin);
		}
	}
	for (const auto& [Guid, Name] : Desired)
	{
		ModifyPins();
		auto* Pin = CreatePin(EGPD_Output, TEXT("QuestOutcome"), Name);
		Pin->PersistentGuid = Guid;
		Active.Add(Pin);
	}

	Active.Sort([](const UEdGraphPin& A, const UEdGraphPin& B) { return A.PinName.LexicalLess(B.PinName); });
	Active.Append(Orphans);
	int32 Next = 0;
	for (UEdGraphPin*& Pin : Pins)
	{
		if (!IsIncomingSignalPin(Pin)) continue;
		UEdGraphPin* Ordered = Active[Next++];
		if (Pin != Ordered)
		{
			ModifyPins();
			Pin = Ordered;
		}
	}
	if (bChanged)
	{
		if (UEdGraph* Graph = GetGraph()) Graph->NotifyGraphChanged();
	}
}

UEdGraphPin* UQuestlineNode_Entry::FindActiveOutcomePin(const FIncomingSignalPinSpec& Spec) const
{
	if (!Spec.bExposed || !Spec.SourceNodeGuid.IsValid()) return nullptr;
	const FGuid Guid = GetSignalPinGuid(Spec);
	const auto* Found = Pins.FindByPredicate([Guid](const UEdGraphPin* Pin)
	{
		return IsIncomingSignalPin(Pin) && !Pin->bOrphanedPin && Pin->PersistentGuid == Guid;
	});
	return Found ? *Found : nullptr;
}

const FIncomingSignalPinSpec* UQuestlineNode_Entry::FindExposedSignal(const UEdGraphPin& Pin) const
{
	if (!IsIncomingSignalPin(&Pin) || Pin.bOrphanedPin || !Pin.PersistentGuid.IsValid()) return nullptr;
	return IncomingSignals.FindByPredicate([&Pin](const FIncomingSignalPinSpec& Spec)
	{
		return Spec.bExposed && Spec.SourceNodeGuid.IsValid() && GetSignalPinGuid(Spec) == Pin.PersistentGuid;
	});
}

FText UQuestlineNode_Entry::GetPinDisplayName(const UEdGraphPin* Pin) const
{
	if (IsIncomingSignalPin(Pin) && Pin->bOrphanedPin && !Pin->PinFriendlyName.IsEmpty())
	{
		return Pin->PinFriendlyName;
	}
	return Super::GetPinDisplayName(Pin);
}

void UQuestlineNode_Entry::BindLegacyOutcomePins()
{
	if (!Pins.ContainsByPredicate([](const UEdGraphPin* Pin)
	{
		return IsIncomingSignalPin(Pin) && !Pin->PersistentGuid.IsValid();
	})) return;

	// An active legacy pin belongs to the exposed spec that produced its name. An orphan has less
	// evidence, so count both short and fully disambiguated names across all saved specs.
	TMap<FName, TArray<FGuid>> ActiveByName;
	TMap<FName, TArray<FGuid>> LegacyByName;
	TArray<FIncomingSignalPinSpec> AllExposed = IncomingSignals;
	for (FIncomingSignalPinSpec& Spec : AllExposed) Spec.bExposed = true;
	for (int32 Index = 0; Index < IncomingSignals.Num(); ++Index)
	{
		const FIncomingSignalPinSpec& Spec = IncomingSignals[Index];
		if (!Spec.SourceNodeGuid.IsValid()) continue;

		const FGuid Guid = GetSignalPinGuid(Spec);
		const FName CurrentName = BuildDisambiguatedPinName(Spec, IncomingSignals);
		if (Spec.bExposed) ActiveByName.FindOrAdd(CurrentName).AddUnique(Guid);
		LegacyByName.FindOrAdd(BuildDisambiguatedPinName(AllExposed[Index], AllExposed)).AddUnique(Guid);
		const TArray<FIncomingSignalPinSpec> Alone{Spec};
		LegacyByName.FindOrAdd(BuildDisambiguatedPinName(Alone[0], Alone)).AddUnique(Guid);
	}

	for (const bool bOrphaned : {false, true})
	{
		const auto& Candidates = bOrphaned ? LegacyByName : ActiveByName;
		for (UEdGraphPin* Pin : Pins)
		{
			if (!IsIncomingSignalPin(Pin) || Pin->PersistentGuid.IsValid() || Pin->bOrphanedPin != bOrphaned) continue;
			const auto* Matches = Candidates.Find(Pin->PinName);
			if (!Matches || Matches->Num() != 1) continue;

			const FGuid Owner = (*Matches)[0];
			const bool bAlreadyClaimed = Pins.ContainsByPredicate([&](const UEdGraphPin* Other)
			{
				return Other != Pin && IsIncomingSignalPin(Other) && (Other->PersistentGuid == Owner ||
					(!Other->PersistentGuid.IsValid() && Other->bOrphanedPin == bOrphaned && Other->PinName == Pin->PinName));
			});
			if (!bAlreadyClaimed) Pin->PersistentGuid = Owner;
		}
	}
}

void UQuestlineNode_Entry::RemapLocalIncomingSources(const TMap<FGuid, FGuid>& SourceRemap)
{
	Modify();
	BindLegacyOutcomePins();
	TMap<FGuid, FGuid> PinRemap;
	for (FIncomingSignalPinSpec& Spec : IncomingSignals)
	{
		if (!Spec.ParentAsset.IsNull()) continue;
		const FGuid* Replacement = SourceRemap.Find(Spec.SourceNodeGuid);
		if (!Replacement) continue;

		const FGuid PreviousPin = GetSignalPinGuid(Spec);
		Spec.SourceNodeGuid = *Replacement;
		PinRemap.Add(PreviousPin, GetSignalPinGuid(Spec));
	}
	for (UEdGraphPin* Pin : Pins)
	{
		if (!IsIncomingSignalPin(Pin)) continue;
		if (const FGuid* Replacement = PinRemap.Find(Pin->PersistentGuid)) Pin->PersistentGuid = *Replacement;
	}
}

void UQuestlineNode_Entry::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// Use member-property name so edits to fields inside IncomingSignals[N] (e.g., bExposed toggle) register as IncomingSignals
	// changes. GetPropertyName() returns the innermost field name, which would miss nested-struct edits.
	const FName MemberName = PropertyChangedEvent.MemberProperty ? PropertyChangedEvent.MemberProperty->GetFName() : NAME_None;
	
	if (MemberName == GET_MEMBER_NAME_CHECKED(UQuestlineNode_Entry, IncomingSignals))
	{
		RefreshOutcomePins();
	}
	
	if (PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UQuestlineNode_Entry, bShowDeactivationPins))
	{
		Modify();
		UEdGraphPin** Deactivation = Pins.FindByPredicate([](const UEdGraphPin* Pin)
		{
			return Pin && Pin->Direction == EGPD_Output && Pin->PinType.PinCategory == TEXT("QuestDeactivated");
		});
		UEdGraphPin* DeactivationPin = Deactivation ? *Deactivation : nullptr;

		if (bShowDeactivationPins)
		{
			if (UEdGraphPin* Pin = DeactivationPin)
			{
				Pin->bOrphanedPin = false;
			}
			else
			{
				CreatePin(EGPD_Output, TEXT("QuestDeactivated"), TEXT("Deactivated"));
			}
		}
		else
		{
			if (UEdGraphPin* Pin = DeactivationPin)
			{
				if (Pin->LinkedTo.Num() > 0)
				{
					Pin->bOrphanedPin = true;
				}
				else
				{
					Pin->BreakAllPinLinks(); RemovePin(Pin);
				}
			}
		}

		if (UEdGraph* Graph = GetGraph())
		{
			Graph->NotifyGraphChanged();
		}
	}
}

void UQuestlineNode_Entry::GetNodeContextMenuActions(UToolMenu* Menu, UGraphNodeContextMenuContext* Context) const
{
	Super::GetNodeContextMenuActions(Menu, Context);
	if (!CanEditInGraph(this)) return;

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
				FExecuteAction::CreateLambda([NodePtr = const_cast<UQuestlineNode_Entry*>(this), PinRef = FEdGraphPinReference(Pin)]()
				{
					NodePtr->RemoveIncomingPin(PinRef.Get());
				}),
				FCanExecuteAction::CreateLambda([PinRef = FEdGraphPinReference(Pin)]()
				{
					const auto* Current = PinRef.Get();
					return Current && Current->LinkedTo.IsEmpty();
				}))
		);
		return;
	}

	// Node-body context — Import and Clear Unused.
	FToolMenuSection& Section = Menu->AddSection(TEXT("EntryNode"), NSLOCTEXT("SimpleQuestEditor", "EntryNodeSection", "Start"));

	Section.AddMenuEntry(
		TEXT("ImportOutcomePins"),
		NSLOCTEXT("SimpleQuestEditor", "ImportOutcomePins_Label", "Import Outcome Pins"),
		NSLOCTEXT("SimpleQuestEditor", "ImportOutcomePins_Tooltip",
			"Scan parent graphs for outcome tags and import them as incoming outcome pins"),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([NodePtr = const_cast<UQuestlineNode_Entry*>(this)]()
		{
			NodePtr->ImportOutcomePinsFromParent();
		}))
	);

	Section.AddMenuEntry(
		TEXT("ClearUnusedIncomingPins"),
		NSLOCTEXT("SimpleQuestEditor", "ClearUnusedIncomingPins_Label", "Clear Unused Incoming Pins"),
		NSLOCTEXT("SimpleQuestEditor", "ClearUnusedIncomingPins_Tooltip",
			"Unexpose every incoming signal pin that has no downstream wiring. Spec entries are kept — re-run Import to re-expose them."),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([NodePtr = const_cast<UQuestlineNode_Entry*>(this)]()
		{
			NodePtr->ClearUnusedIncomingPins();
		}))
	);
}

void UQuestlineNode_Entry::ImportOutcomePinsFromParent()
{
	if (!CanEditInGraph(this)) return;
	if (!GetGraph()) return;

	/**
	 * Determine our own asset so we can mark cross-asset sources. ParentAsset on a spec stays empty when the source
	 * pin lives in the same asset as this Entry.
	 */
	const UQuestlineGraph* OwnAsset = FQuestlineGraphTraversalPolicy::ResolveContainingAsset(GetGraph());

	// Walk parent assets for outcome pins routing into this Entry.
	const auto& TraversalPolicy = ISimpleQuestEditorModule::Get().GetTraversalPolicy();
	TSet<FQuestEffectiveSource> ReachingSources;
	TraversalPolicy.CollectEntryReachingSources(GetGraph(), ReachingSources);

	// Each routed outcome pin maps to one qualified target — the data we want reflected in a spec.
	struct FQualifiedTarget
	{
		FGuid SourceNodeGuid;
		FGameplayTag Outcome;
		FSoftObjectPath ParentAsset;
		FString SourceLabel;

		bool MatchesIdentity(const FIncomingSignalPinSpec& Spec) const
		{
			return Spec.SourceNodeGuid == SourceNodeGuid && Spec.Outcome == Outcome && Spec.ParentAsset == ParentAsset;
		}
	};

	TArray<FQualifiedTarget> Targets;
	for (const FQuestEffectiveSource& Source : ReachingSources)
	{
		if (!Source.Pin) continue;
		if (Source.Pin->PinName.IsNone()) continue;

		/**
		 * Two accepted source-pin shapes: QuestOutcome (specific outcome from a parent node) and QuestActivation with pin name
		 * "Any Outcome" (unconditional source — any-outcome-from-this-parent spec). Entry "Entered" pins never appear here —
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
			// Leave Outcome invalid — marks this as an any-outcome-from-source spec.
		}
		else
		{
			continue;
		}

		const UQuestlineNode_ContentBase* ContentNode = Cast<UQuestlineNode_ContentBase>(Source.Pin->GetOwningNode());
		if (!ContentNode) continue;

		const FGuid SourceGuid = ContentNode->QuestGuid;
		if (!SourceGuid.IsValid()) continue;

		FQualifiedTarget Target;
		Target.SourceNodeGuid = SourceGuid;
		Target.Outcome = Outcome;
		Target.ParentAsset = (Source.Asset && Source.Asset != OwnAsset) ? FSoftObjectPath(Source.Asset) : FSoftObjectPath();
		Target.SourceLabel = ContentNode->NodeLabel.ToString();
		Targets.Add(Target);
	}

	// Decide per-target action: re-enable existing, refresh label on existing, or append new.
	TArray<int32> IndicesToReEnable;
	TArray<int32> IndicesToRefreshLabel;
	TArray<FQualifiedTarget> SpecsToAdd;
	for (const FQualifiedTarget& Target : Targets)
	{
		int32 MatchIndex = INDEX_NONE;
		for (int32 i = 0; i < IncomingSignals.Num(); ++i)
		{
			if (Target.MatchesIdentity(IncomingSignals[i])) { MatchIndex = i; break; }
		}

		if (MatchIndex == INDEX_NONE) { SpecsToAdd.Add(Target); continue; }

		if (!IncomingSignals[MatchIndex].bExposed) IndicesToReEnable.Add(MatchIndex);
		if (IncomingSignals[MatchIndex].CachedSourceLabel != Target.SourceLabel) IndicesToRefreshLabel.Add(MatchIndex);
	}

	// Stale pruning: exposed specs whose identity triple no longer appears in Targets.
	TArray<int32> StaleIndices;
	for (int32 i = 0; i < IncomingSignals.Num(); ++i)
	{
		const FIncomingSignalPinSpec& Spec = IncomingSignals[i];
		if (!Spec.bExposed) continue;
		if (!Targets.ContainsByPredicate([&Spec](const FQualifiedTarget& T) { return T.MatchesIdentity(Spec); })) StaleIndices.Add(i);
	}

	const bool bWouldImport       = SpecsToAdd.Num() > 0 || IndicesToReEnable.Num() > 0;
	const bool bWouldPrune        = StaleIndices.Num() > 0;
	const bool bWouldRefreshLabel = IndicesToRefreshLabel.Num() > 0;
	if (!bWouldImport && !bWouldPrune && !bWouldRefreshLabel)
	{
		FNotificationInfo Info(Targets.IsEmpty()
			? NSLOCTEXT("SimpleQuestEditor", "NoParentOutcomes", "No outcome tags are routed into this graph's parent Activate pin")
			: NSLOCTEXT("SimpleQuestEditor", "CurrentParentOutcomes", "Incoming outcomes are up to date"));
		Info.ExpireDuration = 3.0f;
		FSlateNotificationManager::Get().AddNotification(Info);
		return;
	}

	TArray<FIncomingSignalPinSpec> UpdatedSignals = IncomingSignals;
	for (int32 Index : StaleIndices) UpdatedSignals[Index].bExposed = false;
	for (int32 Index : IndicesToReEnable) UpdatedSignals[Index].bExposed = true;
	for (int32 Index : IndicesToRefreshLabel)
	{
		// Refresh label from the matching target.
		for (const FQualifiedTarget& Target : Targets)
		{
			if (Target.MatchesIdentity(UpdatedSignals[Index])) { UpdatedSignals[Index].CachedSourceLabel = Target.SourceLabel; break; }
		}
	}
	for (const FQualifiedTarget& Target : SpecsToAdd)
	{
		FIncomingSignalPinSpec Spec;
		Spec.SourceNodeGuid = Target.SourceNodeGuid;
		Spec.Outcome = Target.Outcome;
		Spec.ParentAsset = Target.ParentAsset;
		Spec.CachedSourceLabel = Target.SourceLabel;
		Spec.bExposed = true;
		if (!Spec.ParentAsset.IsNull())
		{
			Spec.PersistentPinGuid = FGuid::NewGuid();
		}
		UpdatedSignals.Add(Spec);
	}

	TSet<FName> DesiredNames;
	for (const FIncomingSignalPinSpec& Spec : UpdatedSignals)
	{
		if (!Spec.bExposed || !Spec.SourceNodeGuid.IsValid()) continue;
		const FName Name = BuildDisambiguatedPinName(Spec, UpdatedSignals);
		if (DesiredNames.Contains(Name))
		{
			FNotificationInfo Info(FText::Format(NSLOCTEXT("SimpleQuestEditor", "AmbiguousIncomingOutput",
				"More than one incoming signal would use '{0}'. Rename a source or choose distinct outcomes, then import again."), FText::FromName(Name)));
			Info.ExpireDuration = 6.0f;
			FSlateNotificationManager::Get().AddNotification(Info);
			return;
		}
		DesiredNames.Add(Name);
	}

	const FScopedTransaction Transaction(NSLOCTEXT("SimpleQuestEditor", "ImportOutcomePins_Undo", "Import Outcome Pins"));
	Modify();
	IncomingSignals = MoveTemp(UpdatedSignals);
	RefreshOutcomePins();

	const int32 ImportedCount = SpecsToAdd.Num() + IndicesToReEnable.Num();
	// Four-way toast matrix. Label-refresh alone falls through to a dedicated message.
	if (ImportedCount > 0 && StaleIndices.Num() > 0)
	{
		FNotificationInfo Info(FText::Format(
			NSLOCTEXT("SimpleQuestEditor", "ImportedAndPrunedOutcomes", "Imported {0} outcome pin(s); flagged {1} stale pin(s) for cleanup"),
			FText::AsNumber(ImportedCount), FText::AsNumber(StaleIndices.Num())));
		Info.ExpireDuration = 3.5f;
		FSlateNotificationManager::Get().AddNotification(Info);
	}
	else if (ImportedCount > 0)
	{
		FNotificationInfo Info(FText::Format(
			NSLOCTEXT("SimpleQuestEditor", "ImportedOutcomes", "Imported {0} outcome pin(s)"),
			FText::AsNumber(ImportedCount)));
		Info.ExpireDuration = 3.0f;
		FSlateNotificationManager::Get().AddNotification(Info);
	}
	else if (StaleIndices.Num() > 0)
	{
		FNotificationInfo Info(FText::Format(
			NSLOCTEXT("SimpleQuestEditor", "PrunedOutcomes", "Flagged {0} stale pin(s) for cleanup; no new outcomes to import"),
			FText::AsNumber(StaleIndices.Num())));
		Info.ExpireDuration = 3.0f;
		FSlateNotificationManager::Get().AddNotification(Info);
	}
	else if (IndicesToRefreshLabel.Num() > 0)
	{
		FNotificationInfo Info(FText::Format(
			NSLOCTEXT("SimpleQuestEditor", "RefreshedSourceLabels", "Refreshed source labels for {0} spec(s)"),
			FText::AsNumber(IndicesToRefreshLabel.Num())));
		Info.ExpireDuration = 3.0f;
		FSlateNotificationManager::Get().AddNotification(Info);
	}
}

bool UQuestlineNode_Entry::IsIncomingSignalPin(const UEdGraphPin* Pin)
{
	return Pin
		&& Pin->Direction == EGPD_Output
		&& Pin->PinType.PinCategory == TEXT("QuestOutcome");
}

void UQuestlineNode_Entry::RemoveIncomingPin(UEdGraphPin* Pin)
{
	if (!CanEditInGraph(this) || !IsIncomingSignalPin(Pin) || !Pin->LinkedTo.IsEmpty()) return;

	const FScopedTransaction Transaction(NSLOCTEXT("SimpleQuestEditor", "RemoveIncomingPin_Undo", "Remove Incoming Pin"));
	Modify();
	if (const auto* Spec = FindExposedSignal(*Pin))
	{
		const int32 Index = static_cast<int32>(Spec - IncomingSignals.GetData());
		IncomingSignals[Index].bExposed = false;
		RefreshOutcomePins();
	}
	else if (Pin->bOrphanedPin)
	{
		RemovePin(Pin);
		if (UEdGraph* Graph = GetGraph()) Graph->NotifyGraphChanged();
	}
}

void UQuestlineNode_Entry::ClearUnusedIncomingPins()
{
	if (!CanEditInGraph(this)) return;
	TArray<int32> UnusedIndices;
	for (int32 i = 0; i < IncomingSignals.Num(); ++i)
	{
		const FIncomingSignalPinSpec& Spec = IncomingSignals[i];
		const UEdGraphPin* Pin = FindActiveOutcomePin(Spec);
		if (Pin && Pin->LinkedTo.IsEmpty()) UnusedIndices.Add(i);
	}

	if (UnusedIndices.Num() == 0)
	{
		FNotificationInfo Info(NSLOCTEXT("SimpleQuestEditor", "NoUnusedIncomingPins",
			"No unused incoming pins to clear — every exposed pin has downstream wiring."));
		Info.ExpireDuration = 3.0f;
		FSlateNotificationManager::Get().AddNotification(Info);
		return;
	}

	const FScopedTransaction Transaction(NSLOCTEXT("SimpleQuestEditor", "ClearUnusedIncomingPins_Undo", "Clear Unused Incoming Pins"));
	Modify();
	for (int32 Index : UnusedIndices) IncomingSignals[Index].bExposed = false;
	RefreshOutcomePins();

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


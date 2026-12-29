// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "QuestlineNodeBase.h"
#include "Types/IncomingSignalPinSpec.h"
#include "QuestlineNode_Entry.generated.h"

class UQuestlineNode_ContentBase;

/** What Refresh from Sources changed on a Start node. All three are zero when the node already matched what is wired in. */
struct FStartNodeRefreshResult
{
	/** Pins added, counting one that had been hidden and is shown again. */
	int32 Imported = 0;

	/** Pins hidden because their source is no longer wired in. One with a wire stays on the node as a stale pin. */
	int32 MarkedStale = 0;

	/** Pins whose source node was renamed since the last refresh. */
	int32 Relabeled = 0;
};

UCLASS()
class UQuestlineNode_Entry : public UQuestlineNodeBase
{
	GENERATED_BODY()

public:
	virtual void AllocateDefaultPins() override;
	virtual void PostLoad() override;
	virtual FText GetNodeTitle(ENodeTitleType::Type TitleType) const override;
	virtual FLinearColor GetNodeTitleColor() const override;
	virtual bool CanUserDeleteNode() const override { return false; }
	virtual bool CanDuplicateNode() const override { return false; }

	/**
	 * Source-qualified incoming signal specs. Each spec with bExposed=true generates an output pin whose name is
	 * disambiguated against sibling specs. Session 20: raw EditAnywhere array for interim editing; Session 20b
	 * replaces with a custom details panel tree grouped by source.
	 */
	UPROPERTY(EditAnywhere, Category = "Quest")
	TArray<FIncomingSignalPinSpec> IncomingSignals;

	UPROPERTY(EditAnywhere, Category = "Quest")
	bool bShowDeactivationPins = false;

	/**
	 * Makes the outcome pins match IncomingSignals (exposed specs only). Pass what GetSignalPinNames returned before IncomingSignals
	 * changed: a pin that has another name now is renamed, so it keeps its wires. Without it, a pin is only known by its name.
	 */
	void RefreshOutcomePins(const TArray<FName>& PreviousNames = {});

	/** The name of each signal's pin, in the order of IncomingSignals. None for a signal without one. */
	TArray<FName> GetSignalPinNames() const;

	/** The signal that one of this node's pins stands for. Null for Entered, for Deactivated, and for a stale pin. */
	const FIncomingSignalPinSpec* FindSignalForPin(const UEdGraphPin* Pin) const;

	virtual void RefreshPinsFromData() override { Super::RefreshPinsFromData(); SyncDeactivationPin(); RefreshOutcomePins(); }

	/**
	 * Computes the disambiguated output pin name for an exposed spec given all exposed specs on this Entry. Public so the compiler
	 * can resolve pins deterministically. See implementation for the graded disambiguation rules.
	 */
	static FName BuildDisambiguatedPinName(const FIncomingSignalPinSpec& Spec, const TArray<FIncomingSignalPinSpec>& AllSpecs);

	virtual void PreEditChange(FProperty* PropertyAboutToChange) override;
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	virtual void GetNodeContextMenuActions(UToolMenu* Menu, UGraphNodeContextMenuContext* Context) const override;

	/**
	 * Refresh from Sources. Scans the parent graphs for outcome pins routing into this Entry and imports them as source-qualified
	 * specs. Safe to call repeatedly - identity matching prevents duplicates and refreshes CachedSourceLabel when the source was
	 * renamed. Returns what it changed and shows nothing.
	 */
	FStartNodeRefreshResult ImportOutcomePinsFromParent();

	/**
	 * Runs ImportOutcomePinsFromParent and says what it did in a toast. Invoked from the context menu's "Import Outcome Pins"
	 * entry and the details panel's "Refresh from Sources" button.
	 */
	void ImportOutcomePinsFromParentAndNotify();

	/** The signals that are wired into this graph from its parent graphs right now, whether or not this node has a pin for them. */
	TArray<FIncomingSignalPinSpec> FindSignalsWiredIn() const;

	/**
	 * Points each incoming signal whose source was copied together with this Entry at the copy, and leaves the rest alone. Pins
	 * keep their wires. CopyByOriginal finds a copied node by the QuestGuid of the node it was copied from.
	 */
	void FollowCopiedSources(const TMap<FGuid, const UQuestlineNode_ContentBase*>& CopyByOriginal);

private:
	/** The pin names from just before an edit in the details panel, so PostEditChangeProperty can rename pins instead of replacing them. */
	TArray<FName> PinNamesBeforeEdit;

	/** Makes the Deactivated pin follow bShowDeactivationPins; turned off, it's removed if unwired and kept as a stale pin if wired. */
	void SyncDeactivationPin();
	
	/**
	 * True if this pin is a spec-generated incoming signal pin on the Entry node. Spec pins are the QuestOutcome category outputs;
	 * the "Entered" sentinel is QuestActivation and the "Deactivated" pin is QuestDeactivated, so a simple category+direction check
	 * distinguishes them without consulting the IncomingSignals array.
	 */
	static bool IsIncomingSignalPin(const UEdGraphPin* Pin);
	
	/**
	 * Context-menu handler for "Remove Incoming Pin" on a specific spec pin. Finds the matching IncomingSignals entry by recomputing
	 * the disambiguated pin name and flips bExposed to false; the spec entry persists so future Import recognizes it. Orphaned
	 * pins (no matching spec) are removed directly. No-op if PinName doesn't match any spec or orphan pin.
	 */
	void RemoveIncomingPinByName(FName PinName);

	/**
	 * Context-menu handler for "Clear Unused Incoming Pins" on the Entry node body. Sweeps every exposed spec whose generated pin
	 * has zero LinkedTo connections and flips bExposed to false on each. Toast message reports the count cleared (or "nothing to
	 * clear" if all exposed pins are wired).
	 */
	void ClearUnusedIncomingPins();

};
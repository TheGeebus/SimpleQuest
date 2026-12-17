// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "QuestlineNodeBase.h"
#include "Types/IncomingSignalPinSpec.h"
#include "QuestlineNode_Entry.generated.h"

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
	 * Incoming signals own their output pins by parent asset, source node GUID and outcome. Exposure controls
	 * whether the pin can route, while its display name may change as other pins are shown or hidden.
	 */
	UPROPERTY(EditAnywhere, Category = "Quest")
	TArray<FIncomingSignalPinSpec> IncomingSignals;

	UPROPERTY(EditAnywhere, Category = "Quest")
	bool bShowDeactivationPins = false;

	/**
	 * Surgically adds/removes outcome output pins to match IncomingSignals (exposed specs only) without disturbing
	 * existing wiring.
	 */
	void RefreshOutcomePins();
	virtual void RefreshPinsFromData() override { Super::RefreshPinsFromData(); SyncDeactivationPin(); RefreshOutcomePins(); }

	/** The active outcome output for a spec. Execution and stale outputs are ignored. */
	UEdGraphPin* FindActiveOutcomePin(const FIncomingSignalPinSpec& Spec) const;
	const FIncomingSignalPinSpec* FindExposedSignal(const UEdGraphPin& Pin) const;

	/** Reject two sources claiming the same persistent pin, including pins inherited from a live layout. */
	bool HasConsistentSignalPinOwners(const UQuestlineNode_Entry* Previous = nullptr) const;

	/** Rebind copied pins and specs together when Unreal pastes a local source alongside this Entry. */
	void RemapLocalIncomingSources(const TMap<FGuid, FGuid>& SourceRemap);

	virtual FText GetPinDisplayName(const UEdGraphPin* Pin) const override;

	/** Computes the display and graph-exchange name. Wiring is resolved by persistent identity. */
	static FName BuildDisambiguatedPinName(const FIncomingSignalPinSpec& Spec, const TArray<FIncomingSignalPinSpec>& AllSpecs);

	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	virtual void GetNodeContextMenuActions(UToolMenu* Menu, UGraphNodeContextMenuContext* Context) const override;

	/**
	 * Scans the parent graphs for outcome pins routing into this Entry and imports them as source-qualified specs. Safe to
	 * call repeatedly — identity matching prevents duplicates and refreshes CachedSourceLabel when the source was renamed.
	 * Invoked from the context menu's "Import Outcome Pins" entry and the details panel's "Refresh from Sources" button.
	 */
	void ImportOutcomePinsFromParent();

private:
	/** Makes the Deactivated pin follow bShowDeactivationPins; turned off, it's removed if unwired and kept as a stale pin if wired. */
	void SyncDeactivationPin();

	static FGuid GetSignalPinGuid(const FIncomingSignalPinSpec& Spec);
	void BindLegacyOutcomePins();
	
	/**
	 * True if this pin is a spec-generated incoming signal pin on the Entry node. Spec pins are the QuestOutcome category outputs;
	 * the "Entered" sentinel is QuestActivation and the "Deactivated" pin is QuestDeactivated, so a simple category+direction check
	 * distinguishes them without consulting the IncomingSignals array.
	 */
	static bool IsIncomingSignalPin(const UEdGraphPin* Pin);
	
	void RemoveIncomingPin(UEdGraphPin* Pin);

	/**
	 * Context-menu handler for "Clear Unused Incoming Pins" on the Entry node body. Sweeps every exposed spec whose generated pin
	 * has zero LinkedTo connections and flips bExposed to false on each. Toast message reports the count cleared (or "nothing to
	 * clear" if all exposed pins are wired).
	 */
	void ClearUnusedIncomingPins();

};

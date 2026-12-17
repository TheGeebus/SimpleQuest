// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "QuestlineNode_PrerequisiteBase.h"
#include "QuestlineNode_PrerequisiteVariadicBase.generated.h"

/**
 * Shared base for the prerequisite combinators that take any number of conditions: AND and OR. Owns the Condition_N input
 * pins - how many there are, adding and removing them, and the context-menu entries that do it - so the leaves supply only
 * their title and what the combination means. NOT is not one of these: its single input is fixed.
 */
UCLASS(Abstract)
class SIMPLEQUESTEDITOR_API UQuestlineNode_PrerequisiteVariadicBase : public UQuestlineNode_PrerequisiteBase
{
	GENERATED_BODY()
public:
	virtual void AllocateDefaultPins() override;
	virtual void GetNodeContextMenuActions(UToolMenu* Menu, UGraphNodeContextMenuContext* Context) const override;

	/** Adds a condition input after the last one, as one undo step. */
	void AddConditionPin();

	/**
	 * Removes one condition input and renumbers the ones after it, keeping their wires, as one undo step. Does nothing at the
	 * minimum of two conditions, or for a pin that isn't one of this node's condition inputs.
	 */
	void RemoveConditionPin(UEdGraphPin* PinToRemove);

	/**
	 * Re-sync the Condition_N input pins to the current ConditionPinCount. Used by refresh, and by the import to rebuild pins
	 * after ConditionPinCount is restored onto a node allocated with the default count.
	 */
	void SyncConditionPins();
	virtual void RefreshPinsFromData() override { Super::RefreshPinsFromData(); SyncConditionPins(); }

	FORCEINLINE int32 GetConditionPinCount() const { return ConditionPinCount; }

private:
	static constexpr int32 MinConditionPins = 2;

	/**
	 * Authored via the context-menu Add/Remove Condition Pin actions, not the Details panel — hence no EditAnywhere.
	 * meta=(QuestExport) marks it authored config for the interlingua export despite the missing CPF_Edit.
	 */
	UPROPERTY(meta = (QuestExport))
	int32 ConditionPinCount = 2;

	/** Condition_0 through Condition_{Count-1}, in order: the one place the pin naming is spelled out. */
	static TArray<FName> MakeConditionPinNames(int32 Count);
};


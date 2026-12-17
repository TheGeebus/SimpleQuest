// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteVariadicBase.h"
#include "ToolMenu.h"
#include "GraphEditorActions.h"
#include "ScopedTransaction.h"
#include "SimpleQuestLog.h"

TArray<FName> UQuestlineNode_PrerequisiteVariadicBase::MakeConditionPinNames(int32 Count)
{
	TArray<FName> Names;
	Names.Reserve(Count);
	for (int32 i = 0; i < Count; ++i)
	{
		Names.Add(*FString::Printf(TEXT("Condition_%d"), i));
	}
	return Names;
}

void UQuestlineNode_PrerequisiteVariadicBase::AllocateDefaultPins()
{
	for (const FName& PinName : MakeConditionPinNames(ConditionPinCount))
	{
		CreatePin(EGPD_Input, TEXT("QuestPrerequisite"), PinName);
	}
	CreatePin(EGPD_Output, TEXT("QuestPrerequisite"), TEXT("PrereqOut"));
}

void UQuestlineNode_PrerequisiteVariadicBase::GetNodeContextMenuActions(UToolMenu* Menu, UGraphNodeContextMenuContext* Context) const
{
	Super::GetNodeContextMenuActions(Menu, Context);
	if (!CanEditInGraph(this) || Context->bIsDebugging) return;

	// The tooltip names the node by its title ("this AND node"), so one set of entries serves both leaves.
	const FString NodeTitle = GetNodeTitle(ENodeTitleType::MenuTitle).ToString();
	UQuestlineNode_PrerequisiteVariadicBase* MutableThis = const_cast<UQuestlineNode_PrerequisiteVariadicBase*>(this);

	FToolMenuSection& Section = FindOrAddPrerequisiteMenuSection(Menu);
	Section.AddMenuEntry(
		TEXT("AddConditionPin"),
		FText::FromString(TEXT("Add Condition Pin")),
		FText::FromString(FString::Printf(TEXT("Adds another condition input to this %s node"), *NodeTitle)),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([MutableThis]() { MutableThis->AddConditionPin(); }))
	);

	if (Context->Pin
		&& Context->Pin->Direction == EGPD_Input
		&& Context->Pin->PinName.ToString().StartsWith(TEXT("Condition_"))
		&& ConditionPinCount > MinConditionPins)
	{
		UEdGraphPin* TargetPin = const_cast<UEdGraphPin*>(Context->Pin);
		Section.AddMenuEntry(
			TEXT("RemoveConditionPin"),
			FText::FromString(TEXT("Remove Condition Pin")),
			FText::FromString(TEXT("Removes this condition input")),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateLambda([MutableThis, TargetPin]() { MutableThis->RemoveConditionPin(TargetPin); }))
		);
	}
}

void UQuestlineNode_PrerequisiteVariadicBase::AddConditionPin()
{
	if (!CanEditInGraph(this)) return;
	// One undo step for every caller (the menu entry, the + button). Modify() comes before the count changes, because undo
	// restores the node as it stood at its first Modify() in the transaction; the pin sync's own Modify() would capture the
	// new count alongside the old pins.
	const FScopedTransaction Transaction(NSLOCTEXT("SimpleQuestEditor", "AddConditionPin_Undo", "Add Condition Pin"));
	Modify();

	++ConditionPinCount;
	SyncConditionPins();

	UE_LOG(LogSimpleQuest, Verbose, TEXT("UQuestlineNode_PrerequisiteVariadicBase::AddConditionPin: %s node '%s' now has %d condition pins."),
		*GetNodeTitle(ENodeTitleType::MenuTitle).ToString(), *GetName(), ConditionPinCount);
}

void UQuestlineNode_PrerequisiteVariadicBase::SyncConditionPins()
{
	SyncPinsByCategory(EGPD_Input, TEXT("QuestPrerequisite"), MakeConditionPinNames(ConditionPinCount));
}

void UQuestlineNode_PrerequisiteVariadicBase::RemoveConditionPin(UEdGraphPin* PinToRemove)
{
	if (!CanEditInGraph(this) || ConditionPinCount <= MinConditionPins || !PinToRemove) return;

	const TArray<FName> OldNames = MakeConditionPinNames(ConditionPinCount);

	// Find which index is being removed
	int32 RemoveIndex = INDEX_NONE;
	for (int32 i = 0; i < OldNames.Num(); ++i)
	{
		if (FindPin(OldNames[i]) == PinToRemove)
		{
			RemoveIndex = i;
			break;
		}
	}
	if (RemoveIndex == INDEX_NONE) return;

	// One undo step, opened only once there is something to remove. Modify() comes first for the same reason as in
	// AddConditionPin: with no wires to break, nothing else records the node before the count drops.
	const FScopedTransaction Transaction(NSLOCTEXT("SimpleQuestEditor", "RemoveConditionPin_Undo", "Remove Condition Pin"));
	Modify();

	// Save the surviving pins' connections, keyed by the index each will have after the removal
	TMap<int32, TArray<UEdGraphPin*>> ShiftedConnections;
	int32 NewIndex = 0;
	for (int32 i = 0; i < OldNames.Num(); ++i)
	{
		if (i == RemoveIndex) continue;
		if (UEdGraphPin* Pin = FindPin(OldNames[i]))
		{
			if (Pin->LinkedTo.Num() > 0)
			{
				ShiftedConnections.Add(NewIndex, Pin->LinkedTo);
			}
			Pin->BreakAllPinLinks();
		}
		++NewIndex;
	}
	PinToRemove->BreakAllPinLinks();

	// Resize: the sync removes the extra, now-unwired pin and keeps the names sequential
	--ConditionPinCount;
	const TArray<FName> NewNames = MakeConditionPinNames(ConditionPinCount);
	SyncPinsByCategory(EGPD_Input, TEXT("QuestPrerequisite"), NewNames);

	// Re-establish the connections on the renumbered pins
	for (auto& [Index, LinkedPins] : ShiftedConnections)
	{
		if (UEdGraphPin* Pin = FindPin(NewNames[Index]))
		{
			for (UEdGraphPin* LinkedPin : LinkedPins)
			{
				Pin->MakeLinkTo(LinkedPin);
			}
		}
	}
	
	UE_LOG(LogSimpleQuest, Verbose, TEXT("UQuestlineNode_PrerequisiteVariadicBase::RemoveConditionPin: %s node '%s' removed condition %s; %d remain."),
		*GetNodeTitle(ENodeTitleType::MenuTitle).ToString(), *GetName(), *GetConditionPinLabel(RemoveIndex).ToString(), ConditionPinCount);
}


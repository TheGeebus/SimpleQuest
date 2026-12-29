// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Graph/QuestlineGraphSchema.h"
#include "Misc/AutomationTest.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteAnd.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteOr.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteVariadicBase.h"
#include "Tests/QuestGraphFixture.h"
#include "UObject/Package.h"

namespace
{
	constexpr EAutomationTestFlags PrereqNodeTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** The title of the step Ctrl+Z would undo next, or empty when there is nothing to undo. */
	FString NextUndoTitle()
	{
		return GEditor->Trans->GetUndoContext().Title.ToString();
	}

	/**
	 * An AND or OR node with its default two conditions, added to the graph. RF_Transactional is what lets Modify() record
	 * the node for undo at all: without it every undo below would leave the node untouched, whatever the code under test does.
	 */
	UQuestlineNode_PrerequisiteVariadicBase* AddVariadicNode(UEdGraph* Graph, UClass* LeafClass)
	{
		UQuestlineNode_PrerequisiteVariadicBase* Node =
			NewObject<UQuestlineNode_PrerequisiteVariadicBase>(Graph, LeafClass, NAME_None, RF_Transactional);
		Node->CreateNewGuid();
		Node->AllocateDefaultPins();
		Graph->AddNode(Node, false, false);
		return Node;
	}

	/** Counts the node's Condition_N input pins, apart from its stored count: an undo of a half-changed node leaves the two disagreeing. */
	int32 CountConditionPins(const UEdGraphNode* Node)
	{
		int32 Count = 0;
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin->Direction == EGPD_Input && Pin->PinName.ToString().StartsWith(TEXT("Condition_"))) ++Count;
		}
		return Count;
	}

	/** True when the named input and Source's output each list the other. A wire only one end knows about is broken. */
	bool AreLinked(const UEdGraphNode* Node, const TCHAR* InputName, const UEdGraphNode* Source)
	{
		UEdGraphPin* Input = Node->FindPin(InputName);
		UEdGraphPin* Output = Source->FindPin(TEXT("PrereqOut"));
		return Input && Output && Input->LinkedTo.Contains(Output) && Output->LinkedTo.Contains(Input);
	}
}

/**
 * Adding and removing a condition pin on AND and OR are each one undo step, and undoing one restores the count, the pins,
 * and the wires.
 *
 * Every undo is preceded by a check of its title, and that check is what makes the rest mean anything. An edit that opens
 * no transaction of its own leaves nothing to undo, so UndoTransaction quietly reverts whatever came before it instead, and
 * the assertions after it would be checking the wrong undo.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPrereqNode_ConditionPinEditsUndo, "SimpleQuest.Prerequisite.ConditionPinEditsUndo",
	PrereqNodeTestFlags)
bool FQuestPrereqNode_ConditionPinEditsUndo::RunTest(const FString& Parameters)
{
	if (!GEditor || !GEditor->Trans)
	{
		AddError(TEXT("No editor transaction buffer - this test needs one"));
		return false;
	}

	UEdGraph* Graph = NewObject<UEdGraph>(GetTransientPackage(), NAME_None, RF_Transactional);
	Graph->Schema = UQuestlineGraphSchema::StaticClass();

	for (UClass* LeafClass : { UQuestlineNode_PrerequisiteAnd::StaticClass(), UQuestlineNode_PrerequisiteOr::StaticClass() })
	{
		const FString Leaf = LeafClass->GetName();
		auto Claim = [&Leaf](const TCHAR* What) { return FString::Printf(TEXT("%s: %s"), *Leaf, What); };

		// ADD. The stored count and the pins are checked separately: undo restores the node as it was at its first Modify()
		// in the transaction, so a Modify() that comes after the count changes brings back the new count with the old pins.
		{
			UQuestlineNode_PrerequisiteVariadicBase* Node = AddVariadicNode(Graph, LeafClass);
			Node->AddConditionPin();
			TestEqual(*Claim(TEXT("adding makes three conditions")), CountConditionPins(Node), 3);
			if (!TestEqual(*Claim(TEXT("the next undo is the add")), NextUndoTitle(), FString(TEXT("Add Condition Pin")))) continue;

			QuestTestFixtures::UndoWithoutToast();
			TestEqual(*Claim(TEXT("undoing the add restores the count")), Node->GetConditionPinCount(), 2);
			TestEqual(*Claim(TEXT("undoing the add restores the pins")), CountConditionPins(Node), 2);

			QuestTestFixtures::RedoWithoutToast();
			TestEqual(*Claim(TEXT("redoing the add puts the pin back")), CountConditionPins(Node), 3);
		}

		// REMOVE, NO WIRES. Nothing is wired, so breaking links records nothing, and the node's own Modify() is the only
		// thing that records it before the count drops.
		{
			UQuestlineNode_PrerequisiteVariadicBase* Node = AddVariadicNode(Graph, LeafClass);
			Node->AddConditionPin();
			Node->RemoveConditionPin(Node->FindPin(TEXT("Condition_1")));
			TestEqual(*Claim(TEXT("removing leaves two conditions")), CountConditionPins(Node), 2);
			if (!TestEqual(*Claim(TEXT("the next undo is the remove")), NextUndoTitle(), FString(TEXT("Remove Condition Pin")))) continue;

			QuestTestFixtures::UndoWithoutToast();
			TestEqual(*Claim(TEXT("undoing the remove restores the count")), Node->GetConditionPinCount(), 3);
			TestEqual(*Claim(TEXT("undoing the remove restores the pins")), CountConditionPins(Node), 3);
		}

		// REMOVE, WIRED. Condition_0 and Condition_2 are wired and Condition_1 is removed, so the remove renumbers C's wire
		// onto Condition_1. Undo has to put it back on Condition_2, at both ends of the wire.
		{
			UQuestlineNode_PrerequisiteVariadicBase* Node = AddVariadicNode(Graph, LeafClass);
			UQuestlineNode_PrerequisiteVariadicBase* SourceA = AddVariadicNode(Graph, LeafClass);
			UQuestlineNode_PrerequisiteVariadicBase* SourceC = AddVariadicNode(Graph, LeafClass);
			Node->AddConditionPin();
			Node->FindPin(TEXT("Condition_0"))->MakeLinkTo(SourceA->FindPin(TEXT("PrereqOut")));
			Node->FindPin(TEXT("Condition_2"))->MakeLinkTo(SourceC->FindPin(TEXT("PrereqOut")));

			Node->RemoveConditionPin(Node->FindPin(TEXT("Condition_1")));
			TestTrue(*Claim(TEXT("the remove moves C's wire to Condition_1")), AreLinked(Node, TEXT("Condition_1"), SourceC));
			if (!TestEqual(*Claim(TEXT("the next undo is the remove")), NextUndoTitle(), FString(TEXT("Remove Condition Pin")))) continue;

			QuestTestFixtures::UndoWithoutToast();
			TestTrue(*Claim(TEXT("undo leaves A's wire on Condition_0")), AreLinked(Node, TEXT("Condition_0"), SourceA));
			TestTrue(*Claim(TEXT("undo puts C's wire back on Condition_2")), AreLinked(Node, TEXT("Condition_2"), SourceC));
			UEdGraphPin* Middle = Node->FindPin(TEXT("Condition_1"));
			TestTrue(*Claim(TEXT("undo leaves Condition_1 unwired")), Middle && Middle->LinkedTo.IsEmpty());
		}
	}
	return true;
}

#endif


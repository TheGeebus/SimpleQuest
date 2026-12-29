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
#include "Nodes/QuestlineNode_Step.h"
#include "ScopedTransaction.h"
#include "Tests/QuestGraphFixture.h"
#include "UObject/Package.h"

namespace QuestNodeRefreshTest
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** An empty questline graph. RF_Transactional lets undo record what happens in it. */
	UEdGraph* MakeGraph()
	{
		UEdGraph* Graph = NewObject<UEdGraph>(GetTransientPackage(), NAME_None, RF_Transactional);
		Graph->Schema = UQuestlineGraphSchema::StaticClass();
		return Graph;
	}

	/** A node with its default pins, added to Graph. RF_Transactional lets Modify() record it for undo. */
	template <typename TNode>
	TNode* NewTestNode(UEdGraph* Graph, UClass* Class = TNode::StaticClass())
	{
		TNode* Node = NewObject<TNode>(Graph, Class, NAME_None, RF_Transactional);
		Node->CreateNewGuid();
		Node->AllocateDefaultPins();
		Graph->AddNode(Node, false, false);
		return Node;
	}

	/**
	 * Refresh Nodes as the editor runs it on a selected node (SGraphEditorImpl::ReconstructNodes): in its own transaction,
	 * through the schema, with orphan-pin saving turned off. The engine turns that off; the stale-pin checks below are what
	 * show our nodes keep a wired pin anyway.
	 */
	void RefreshAsTheEditorDoes(UEdGraphNode* Node)
	{
		const FScopedTransaction Transaction(NSLOCTEXT("SimpleQuestTests", "RefreshNodes", "Refresh Node(s)"));
		const bool bSavedSetting = Node->bDisableOrphanPinSaving;
		Node->bDisableOrphanPinSaving = true;
		Node->GetSchema()->ReconstructNode(*Node);
		Node->bDisableOrphanPinSaving = bSavedSetting;
	}
}

/**
 * Refresh Nodes rebuilds an AND or OR node's condition pins to its stored count, as one undo step. A pin is taken off by hand
 * first, and that is checked, so a refresh that does nothing can't pass. The undo is preceded by a check of its title: a
 * refresh that records nothing leaves no undo step of its own, and UndoTransaction would quietly revert something else.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeRefresh_ConditionPins, "SimpleQuest.Node.RefreshRebuildsConditionPins", QuestNodeRefreshTest::Flags)
bool FQuestNodeRefresh_ConditionPins::RunTest(const FString& Parameters)
{
	using namespace QuestNodeRefreshTest;
	if (!GEditor || !GEditor->Trans)
	{
		AddError(TEXT("No editor transaction buffer - this test needs one"));
		return false;
	}

	UEdGraph* Graph = MakeGraph();
	for (UClass* LeafClass : { UQuestlineNode_PrerequisiteAnd::StaticClass(), UQuestlineNode_PrerequisiteOr::StaticClass() })
	{
		const FString Leaf = LeafClass->GetName();
		auto Claim = [&Leaf](const TCHAR* What) { return FString::Printf(TEXT("%s: %s"), *Leaf, What); };

		UQuestlineNode_PrerequisiteVariadicBase* Node = NewTestNode<UQuestlineNode_PrerequisiteVariadicBase>(Graph, LeafClass);
		Node->RemovePin(Node->FindPin(TEXT("Condition_1")));
		if (!TestNull(*Claim(TEXT("Condition_1 after removing it by hand")), Node->FindPin(TEXT("Condition_1")))) continue;

		RefreshAsTheEditorDoes(Node);
		TestNotNull(*Claim(TEXT("refresh puts Condition_1 back")), Node->FindPin(TEXT("Condition_1")));

		const FString NextUndo = GEditor->Trans->GetUndoContext().Title.ToString();
		if (!TestEqual(*Claim(TEXT("the next undo is the refresh")), NextUndo, FString(TEXT("Refresh Node(s)")))) continue;

		QuestTestFixtures::UndoWithoutToast();
		TestNull(*Claim(TEXT("Condition_1 after undoing the refresh")), Node->FindPin(TEXT("Condition_1")));
	}
	return true;
}

/**
 * Refresh Nodes makes a content node's deactivation pins follow Show Deactivation Pins, both ways. The flag is set directly,
 * without the Details panel's handler, as the importer restores it. Turning it off removes an unwired pin and keeps a wired
 * one as a stale pin with its wire, until the wire is gone and a later refresh removes it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeRefresh_DeactivationPins, "SimpleQuest.Node.RefreshMatchesDeactivationPins", QuestNodeRefreshTest::Flags)
bool FQuestNodeRefresh_DeactivationPins::RunTest(const FString& Parameters)
{
	using namespace QuestNodeRefreshTest;
	if (!GEditor || !GEditor->Trans)
	{
		AddError(TEXT("No editor transaction buffer - this test needs one"));
		return false;
	}

	UEdGraph* Graph = MakeGraph();
	UQuestlineNode_Step* Step = NewTestNode<UQuestlineNode_Step>(Graph);
	UQuestlineNode_Step* Target = NewTestNode<UQuestlineNode_Step>(Graph);

	// ON. The flag alone adds no pin, so any pin found after the refresh came from the refresh.
	Step->bShowDeactivationPins = true;
	Target->bShowDeactivationPins = true;
	if (!TestNull(TEXT("the Deactivated pin after setting the flag directly"), Step->FindPin(TEXT("Deactivated")))) return false;
	RefreshAsTheEditorDoes(Step);
	RefreshAsTheEditorDoes(Target);
	TestNotNull(TEXT("refresh adds the Deactivate input"), Step->FindPin(TEXT("Deactivate")));
	UEdGraphPin* Deactivated = Step->FindPin(TEXT("Deactivated"));
	if (!TestNotNull(TEXT("refresh adds the Deactivated output"), Deactivated)) return false;
	UEdGraphPin* TargetIn = Target->FindPin(TEXT("Deactivate"));
	if (!TestNotNull(TEXT("refresh adds the other Step's Deactivate input"), TargetIn)) return false;

	// OFF. Deactivated is wired to the other Step; Deactivate is not wired.
	Deactivated->MakeLinkTo(TargetIn);
	Step->bShowDeactivationPins = false;
	RefreshAsTheEditorDoes(Step);
	TestNull(TEXT("the unwired Deactivate input after the refresh"), Step->FindPin(TEXT("Deactivate")));
	UEdGraphPin* Stale = Step->FindPin(TEXT("Deactivated"));
	TestTrue(TEXT("refresh keeps the wired Deactivated output as a stale pin"), Stale && Stale->bOrphanedPin);
	TestTrue(TEXT("the stale Deactivated output keeps its wire"), Stale && Stale->LinkedTo.Contains(TargetIn));
	if (!Stale) return false;

	// Wire gone. A stale pin with nothing wired to it shows nothing, so the next refresh removes it.
	Stale->BreakAllPinLinks();
	RefreshAsTheEditorDoes(Step);
	TestNull(TEXT("the stale Deactivated pin after a refresh with its wire gone"), Step->FindPin(TEXT("Deactivated")));
	return true;
}

#endif


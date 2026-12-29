// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "Editor/Transactor.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "ScopedTransaction.h"
#include "Tests/QuestGraphFixture.h"
#include "Utilities/SimpleQuestEditorUtils.h"

namespace
{
	constexpr EAutomationTestFlags NavigationTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** A Quest node placed in Graph the way the editor places one, which is what builds its inner graph. */
	UQuestlineNode_Quest* AddQuestNode(UEdGraph* Graph)
	{
		UQuestlineNode_Quest* Quest = NewObject<UQuestlineNode_Quest>(Graph, NAME_None, RF_Transactional);
		Graph->AddNode(Quest, false, false);
		Quest->PostPlacedNewNode();
		return Quest;
	}
}

/**
 * A graph is reachable from the root only while every Quest node on the way down to it is still in its parent graph.
 *
 * The nested case is the one that needs the walk: the inner Quest node is still in its own parent graph, and only the outer
 * one was deleted. A check of one level would call that graph reachable, and Back or Forward would open it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNavigation_GraphReachableFromRoot, "SimpleQuest.Navigation.GraphReachableFromRoot",
	NavigationTestFlags)
bool FQuestNavigation_GraphReachableFromRoot::RunTest(const FString& Parameters)
{
	QuestTestFixtures::FCompileFixture Fixture(TEXT("/Temp/QuestNavigationFixture"));
	if (!TestTrue(TEXT("fixture built"), Fixture.IsValid())) return false;

	UEdGraph* Root = Fixture.Graph->QuestlineEdGraph;
	auto Reachable = [Root](const UEdGraph* Graph) { return FSimpleQuestEditorUtilities::IsGraphReachableFromRoot(Graph, Root); };

	UQuestlineNode_Quest* Outer = AddQuestNode(Root);
	UEdGraph* OuterInner = Outer->GetInnerGraph();
	if (!TestNotNull(TEXT("the outer Quest node's inner graph"), OuterInner)) return false;
	UQuestlineNode_Quest* Nested = AddQuestNode(OuterInner);
	UEdGraph* NestedInner = Nested->GetInnerGraph();
	if (!TestNotNull(TEXT("the nested Quest node's inner graph"), NestedInner)) return false;

	TestTrue(TEXT("the root is reachable"), Reachable(Root));
	TestTrue(TEXT("a Quest node's inner graph is reachable"), Reachable(OuterInner));
	TestTrue(TEXT("a nested inner graph is reachable"), Reachable(NestedInner));
	TestFalse(TEXT("a null graph is reachable"), Reachable(nullptr));

	// Deleted the way the editor deletes: out of the parent's node list, while the node and the graphs inside it live on.
	Root->RemoveNode(Outer);
	TestTrue(TEXT("the deleted Quest node's inner graph still exists"), IsValid(OuterInner));
	TestFalse(TEXT("the deleted Quest node's inner graph is reachable"), Reachable(OuterInner));

	// The nested Quest node is still in its own parent graph; only the walk up finds the deleted one above it.
	TestFalse(TEXT("the graph nested inside the deleted Quest node is reachable"), Reachable(NestedInner));
	return true;
}

/**
 * Undoing a Quest node's placement also undoes the creation of its inner graph, and the engine puts that graph back the way it
 * was the moment it was constructed: flagged as garbage, with no schema. A graph panel still showing it crashes if asked to
 * refresh, so the undo must not refresh a graph it took away. The redo half checks that only that is stopped: the graph the
 * redo brings back is refreshed as before.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNavigation_UndoneInnerGraphIsNotRefreshed, "SimpleQuest.Navigation.UndoneInnerGraphIsNotRefreshed",
	NavigationTestFlags)
bool FQuestNavigation_UndoneInnerGraphIsNotRefreshed::RunTest(const FString& Parameters)
{
	QuestTestFixtures::FCompileFixture Fixture(TEXT("/Temp/QuestUndoInnerGraphFixture"));
	if (!TestTrue(TEXT("fixture built"), Fixture.IsValid())) return false;
	UEdGraph* Root = Fixture.Graph->QuestlineEdGraph;

	// Placed in a transaction of its own, as the editor places one, so the undo below takes back exactly this.
	const FString TransactionTitle = TEXT("Place Quest Node (test)");
	UEdGraph* InnerGraph = nullptr;
	{
		const FScopedTransaction Transaction(FText::FromString(TransactionTitle));
		Root->Modify();
		InnerGraph = AddQuestNode(Root)->GetInnerGraph();
	}
	if (!TestNotNull(TEXT("the new Quest node's inner graph"), InnerGraph)) return false;

	// Counts what a graph panel showing the inner graph would be told. Removed on every way out, since it captures a local.
	int32 RefreshCount = 0;
	const FDelegateHandle Handle = InnerGraph->AddOnGraphChangedHandler(
		FOnGraphChanged::FDelegate::CreateLambda([&RefreshCount](const FEdGraphEditAction&) { ++RefreshCount; }));
	ON_SCOPE_EXIT { InnerGraph->RemoveOnGraphChangedHandler(Handle); };

	// The editor shows a toast for an undo unless it is told not to, and it reads that switch while the undo runs. So does this.
	bool bToastWasOff = false;
	UTransBuffer* Transactions = Cast<UTransBuffer>(GEditor->Trans);
	if (!TestNotNull(TEXT("the editor's transaction buffer"), Transactions)) return false;
	const FDelegateHandle UndoHandle = Transactions->OnUndo().AddLambda(
		[&bToastWasOff](const FTransactionContext&, bool) { bToastWasOff = GEditor->bSquelchTransactionNotification; });
	ON_SCOPE_EXIT { Transactions->OnUndo().Remove(UndoHandle); };

	if (!TestEqual(TEXT("the next undo"), GEditor->Trans->GetUndoContext().Title.ToString(), TransactionTitle)) return false;
	if (!TestTrue(TEXT("the undo ran"), QuestTestFixtures::UndoWithoutToast())) return false;
	TestTrue(TEXT("the editor's undo toast was switched off while the undo ran"), bToastWasOff);
	TestFalse(TEXT("the undone Quest node's inner graph is valid"), IsValid(InnerGraph));
	TestEqual(TEXT("refreshes the undo sent to the inner graph it took away"), RefreshCount, 0);

	RefreshCount = 0;
	if (!TestTrue(TEXT("the redo ran"), QuestTestFixtures::RedoWithoutToast())) return false;
	TestTrue(TEXT("the redone Quest node's inner graph is valid"), IsValid(InnerGraph));
	TestNotNull(TEXT("the redone inner graph's schema"), InnerGraph->GetSchema());
	TestTrue(TEXT("the redo refreshed the inner graph it brought back"), RefreshCount > 0);
	return true;
}

#endif


// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "EdGraphUtilities.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "ISimpleQuestEditorModule.h"
#include "Misc/AutomationTest.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/QuestlineNode_Step.h"
#include "Objectives/CountingQuestObjective.h"
#include "Quests/Quest.h"
#include "Quests/QuestlineGraph.h"
#include "ScopedTransaction.h"
#include "Tests/QuestGraphFixture.h"
#include "Types/QuestPinRole.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "Utilities/QuestlineGraphCompiler.h"
#include "Utilities/SimpleQuestEditorUtils.h"

namespace QuestNodeCopyTest
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** The first node of a type in Graph. With a label, the content node that has it. */
	template <typename TNode>
	TNode* Find(const UEdGraph* Graph, const TCHAR* Label = nullptr)
	{
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			const UQuestlineNode_ContentBase* Content = Cast<UQuestlineNode_ContentBase>(Node);
			if (Label && (!Content || Content->NodeLabel.ToString() != Label)) continue;
			if (TNode* Typed = Cast<TNode>(Node)) return Typed;
		}
		return nullptr;
	}

	/** A content node placed the way the editor places one, which gives it an identity and gives a Quest its inner graph. */
	template <typename TNode>
	TNode* Place(UEdGraph* Graph, const TCHAR* Label)
	{
		TNode* Node = NewObject<TNode>(Graph, NAME_None, RF_Transactional);
		Node->CreateNewGuid();
		Graph->AddNode(Node, false, false);
		Node->PostPlacedNewNode();
		Node->NodeLabel = FText::FromString(Label);
		if (UQuestlineNode_Step* Step = Cast<UQuestlineNode_Step>(static_cast<UEdGraphNode*>(Node)))
		{
			Step->ObjectiveClass = UCountingQuestObjective::StaticClass();   // a Step without one doesn't compile
		}
		Node->AllocateDefaultPins();
		return Node;
	}

	void Wire(const UQuestlineNodeBase* From, const UQuestlineNodeBase* To)
	{
		From->GetPinByRole(EQuestPinRole::AnyOutcomeOut)->MakeLinkTo(To->GetPinByRole(EQuestPinRole::ExecIn));
	}

	/** Runs Refresh from Sources on a Quest's Entry node, and wires each pin it adds to Target. */
	void StartFromEachSource(const UQuestlineNode_Quest* Quest, const UQuestlineNode_ContentBase* Target)
	{
		UQuestlineNode_Entry* Entry = Find<UQuestlineNode_Entry>(Quest->GetInnerGraph());
		Entry->ImportOutcomePinsFromParent();
		TArray<UEdGraphPin*> SignalPins;
		Entry->GetPinsByRole(EQuestPinRole::NamedOutcomeOut, SignalPins);
		for (UEdGraphPin* Pin : SignalPins) { Pin->MakeLinkTo(Target->GetPinByRole(EQuestPinRole::ExecIn)); }
	}

	/**
	 * The Steps First and Second both start the Quest Chapter. In Chapter, each of them has a pin of its own on the Entry node, and
	 * both pins start the Step Opening. Opening starts the Quest Nested, whose Entry node has a pin for Opening that starts the Step
	 * Deep. Chapter's Entry node also keeps a signal from another questline, which no copy should ever touch.
	 */
	struct FCopyFixture : QuestTestFixtures::FCompileFixture
	{
		UEdGraph* Root = nullptr;
		UQuestlineNode_Step* First = nullptr;
		UQuestlineNode_Step* Second = nullptr;
		UQuestlineNode_Quest* Chapter = nullptr;
		FIncomingSignalPinSpec Elsewhere;

		explicit FCopyFixture(const TCHAR* PackageName) : FCompileFixture(PackageName)
		{
			Root = Graph->QuestlineEdGraph;
			First = Find<UQuestlineNode_Step>(Root, TEXT("First"));
			Second = Find<UQuestlineNode_Step>(Root, TEXT("Second"));
			First->QuestGuid = FGuid::NewGuid();
			Second->QuestGuid = FGuid::NewGuid();
			Wire(Find<UQuestlineNode_Entry>(Root), First);
			Wire(Find<UQuestlineNode_Entry>(Root), Second);

			Chapter = Place<UQuestlineNode_Quest>(Root, TEXT("Chapter"));
			Wire(First, Chapter);
			Wire(Second, Chapter);
			UQuestlineNode_Step* Opening = Place<UQuestlineNode_Step>(Chapter->GetInnerGraph(), TEXT("Opening"));
			StartFromEachSource(Chapter, Opening);

			UQuestlineNode_Quest* Nested = Place<UQuestlineNode_Quest>(Chapter->GetInnerGraph(), TEXT("Nested"));
			Wire(Opening, Nested);
			StartFromEachSource(Nested, Place<UQuestlineNode_Step>(Nested->GetInnerGraph(), TEXT("Deep")));

			Elsewhere.ParentAsset = FSoftObjectPath(TEXT("/Game/SomeOtherQuestline.SomeOtherQuestline"));
			Elsewhere.SourceNodeGuid = FGuid::NewGuid();
			Elsewhere.CachedSourceLabel = TEXT("First");
			Find<UQuestlineNode_Entry>(Chapter->GetInnerGraph())->IncomingSignals.Add(Elsewhere);
		}
	};

	/** Copies nodes to text and pastes them into Graph, as Copy and Paste do in the editor. Returns the pasted Quest. */
	UQuestlineNode_Quest* CopyAndPaste(UEdGraph* Graph, std::initializer_list<UObject*> Nodes)
	{
		FString CopiedText;
		FEdGraphUtilities::ExportNodesToText(TSet<UObject*>(Nodes), CopiedText);
		TSet<UEdGraphNode*> Pasted;
		FSimpleQuestEditorUtilities::PasteNodes(Graph, CopiedText, Pasted);
		for (UEdGraphNode* Node : Pasted) { if (UQuestlineNode_Quest* Quest = Cast<UQuestlineNode_Quest>(Node)) return Quest; }
		return nullptr;
	}

	/** Checks that Quest's Entry node has a signal from Source, on a pin that names it and still starts the Step called Target. */
	void TestStartedBy(FAutomationTestBase& Test, const FString& Case, const UQuestlineNode_Quest* Quest, const UQuestlineNode_ContentBase* Source,
		const TCHAR* Target)
	{
		const UQuestlineNode_Entry* Entry = Find<UQuestlineNode_Entry>(Quest->GetInnerGraph());
		const UQuestlineNode_Step* TargetStep = Find<UQuestlineNode_Step>(Quest->GetInnerGraph(), Target);
		const FString SourceLabel = Source->NodeLabel.ToString();
		Test.TestTrue(*FString::Printf(TEXT("%s: %s's Entry node has a signal from %s"), *Case, *Quest->NodeLabel.ToString(), *SourceLabel),
			Entry->IncomingSignals.ContainsByPredicate([Source](const FIncomingSignalPinSpec& Spec) { return Spec.SourceNodeGuid == Source->QuestGuid; }));
		const UEdGraphPin* Pin = Entry->FindPin(FName(*FString::Printf(TEXT("Any (%s)"), *SourceLabel)), EGPD_Output);
		if (!Test.TestNotNull(*FString::Printf(TEXT("%s: the pin for %s"), *Case, *SourceLabel), Pin)) return;
		Test.TestTrue(*FString::Printf(TEXT("%s: the pin for %s still starts %s"), *Case, *SourceLabel, Target),
			Pin->LinkedTo.Contains(TargetStep->GetPinByRole(EQuestPinRole::ExecIn)));
		Test.TestFalse(*FString::Printf(TEXT("%s: %s's Entry node has a stale pin"), *Case, *Quest->NodeLabel.ToString()), Entry->HasStalePins());
	}

	/** Checks that the compiled Quest starts something when Source completes. This is what the game goes by. */
	void TestCompiledSource(FAutomationTestBase& Test, const FString& Case, const UQuestlineGraph* Questline, const UQuestlineNode_Quest* Quest,
		const UQuestlineNode_ContentBase* Source)
	{
		FName SourceTag;
		const UQuest* Compiled = nullptr;
		for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : Questline->GetCompiledNodes())
		{
			if (Pair.Value->GetAuthoredNodeGuid() == Source->QuestGuid) { SourceTag = Pair.Key; }
			if (Pair.Value->GetAuthoredNodeGuid() == Quest->QuestGuid) { Compiled = Cast<UQuest>(Pair.Value); }
		}
		const FQuestEntryRouteList* Routes = Compiled ? Compiled->GetEntryStepTagsByPath().Find(NAME_None) : nullptr;
		Test.TestTrue(*FString::Printf(TEXT("%s: the compiled %s starts something when %s completes"), *Case, *Quest->NodeLabel.ToString(),
			*Source->NodeLabel.ToString()), !SourceTag.IsNone() && Routes && Routes->Destinations.ContainsByPredicate(
				[SourceTag](const FQuestEntryDestination& Route) { return Route.SourceFilter == SourceTag; }));
	}

	/** Checks that the signal from another questline is exactly as it was. */
	void TestElsewhereKept(FAutomationTestBase& Test, const FString& Case, const FCopyFixture& F, const UQuestlineNode_Quest* Quest)
	{
		Test.TestTrue(*FString::Printf(TEXT("%s: the signal from another questline is unchanged"), *Case),
			Find<UQuestlineNode_Entry>(Quest->GetInnerGraph())->IncomingSignals.ContainsByPredicate([&F](const FIncomingSignalPinSpec& Spec)
			{
				return Spec.SourceNodeGuid == F.Elsewhere.SourceNodeGuid && Spec.ParentAsset == F.Elsewhere.ParentAsset
					&& Spec.CachedSourceLabel == F.Elsewhere.CachedSourceLabel;
			}));
	}

	bool Compile(UQuestlineGraph* Questline)
	{
		return ISimpleQuestEditorModule::Get().CreateCompiler()->Compile(Questline);
	}
}

/**
 * A Quest copied together with the Step that starts it is started by the copied Step, through the same wires inside it. Second starts
 * the Quest too but isn't copied, so that signal still names Second. Undoing and redoing the paste ends in the same place.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCopy_PastedWithItsSource, "SimpleQuest.Copy.QuestPastedWithItsSourceStartsFromThePastedSource",
	QuestNodeCopyTest::Flags)
bool FQuestNodeCopy_PastedWithItsSource::RunTest(const FString& Parameters)
{
	using namespace QuestNodeCopyTest;
	if (!GEditor || !GEditor->Trans) { AddError(TEXT("No editor transaction buffer, so this test can't check undo and redo")); return false; }

	FCopyFixture F(TEXT("/Temp/QuestCopyPair"));
	const FString TransactionTitle = TEXT("Paste a Quest and its source (test)");
	UQuestlineNode_Quest* Pasted = nullptr;
	{
		const FScopedTransaction Transaction(FText::FromString(TransactionTitle));
		F.Root->Modify();
		Pasted = CopyAndPaste(F.Root, { F.First, F.Chapter });
	}
	const UQuestlineNode_Step* PastedFirst = Find<UQuestlineNode_Step>(F.Root, TEXT("First_1"));
	if (!TestNotNull(TEXT("the pasted Chapter"), Pasted) || !TestNotNull(TEXT("the pasted First"), PastedFirst)) return false;

	const auto CheckBoth = [&](const FString& When)
	{
		TestStartedBy(*this, When + TEXT(", the copy"), Pasted, PastedFirst, TEXT("Opening"));
		TestStartedBy(*this, When + TEXT(", the copy"), Pasted, F.Second, TEXT("Opening"));
		TestElsewhereKept(*this, When + TEXT(", the copy"), F, Pasted);
		TestStartedBy(*this, When + TEXT(", the original"), F.Chapter, F.First, TEXT("Opening"));
		TestStartedBy(*this, When + TEXT(", the original"), F.Chapter, F.Second, TEXT("Opening"));
	};
	CheckBoth(TEXT("pasted"));

	if (!TestTrue(TEXT("the questline compiles"), Compile(F.Graph))) return false;
	TestCompiledSource(*this, TEXT("the copy"), F.Graph, Pasted, PastedFirst);
	TestCompiledSource(*this, TEXT("the original"), F.Graph, F.Chapter, F.First);

	if (!TestEqual(TEXT("the next undo"), GEditor->Trans->GetUndoContext().Title.ToString(), TransactionTitle)) return false;
	if (!TestTrue(TEXT("the undo ran"), GEditor->UndoTransaction())) return false;
	TestFalse(TEXT("the pasted Chapter is still in the graph after the undo"), F.Root->Nodes.Contains(Pasted));
	if (!TestTrue(TEXT("the redo ran"), GEditor->RedoTransaction())) return false;
	if (!TestTrue(TEXT("the redo brought the pasted Chapter back"), F.Root->Nodes.Contains(Pasted))) return false;
	CheckBoth(TEXT("redone"));
	return true;
}

/**
 * A Quest copied without the Steps that start it still names the original Steps. What's inside it was copied together, though, so the
 * Quest inside it is started by the copied Step beside it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCopy_PastedAlone, "SimpleQuest.Copy.QuestPastedAloneKeepsItsSources", QuestNodeCopyTest::Flags)
bool FQuestNodeCopy_PastedAlone::RunTest(const FString& Parameters)
{
	using namespace QuestNodeCopyTest;

	FCopyFixture F(TEXT("/Temp/QuestCopyAlone"));
	const UQuestlineNode_Quest* Pasted = CopyAndPaste(F.Root, { F.Chapter });
	if (!TestNotNull(TEXT("the pasted Chapter"), Pasted)) return false;
	TestStartedBy(*this, TEXT("the copy"), Pasted, F.First, TEXT("Opening"));
	TestStartedBy(*this, TEXT("the copy"), Pasted, F.Second, TEXT("Opening"));
	TestElsewhereKept(*this, TEXT("the copy"), F, Pasted);

	const UQuestlineNode_Step* PastedOpening = Find<UQuestlineNode_Step>(Pasted->GetInnerGraph(), TEXT("Opening"));
	const UQuestlineNode_Quest* PastedNested = Find<UQuestlineNode_Quest>(Pasted->GetInnerGraph(), TEXT("Nested"));
	if (!TestNotNull(TEXT("the copied Opening"), PastedOpening) || !TestNotNull(TEXT("the copied Nested"), PastedNested)) return false;
	TestStartedBy(*this, TEXT("inside the copy"), PastedNested, PastedOpening, TEXT("Deep"));

	if (!TestTrue(TEXT("the questline compiles"), Compile(F.Graph))) return false;
	TestCompiledSource(*this, TEXT("inside the copy"), F.Graph, PastedNested, PastedOpening);
	return true;
}

/** A duplicated questline is started by its own nodes at every level, and has no identity in common with the original. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCopy_DuplicatedQuestline, "SimpleQuest.Copy.DuplicatedQuestlineStartsFromItsOwnNodes",
	QuestNodeCopyTest::Flags)
bool FQuestNodeCopy_DuplicatedQuestline::RunTest(const FString& Parameters)
{
	using namespace QuestNodeCopyTest;

	FCopyFixture F(TEXT("/Temp/QuestCopyAsset"));
	UQuestlineGraph* Copy = DuplicateObject<UQuestlineGraph>(F.Graph, CreatePackage(TEXT("/Temp/QuestCopyAssetDuplicate")), TEXT("QL_CompileFixtureCopy"));
	if (!TestNotNull(TEXT("the duplicated questline"), Copy)) return false;
	Copy->ClearFlags(RF_Standalone);

	const UQuestlineNode_Step* First = Find<UQuestlineNode_Step>(Copy->QuestlineEdGraph, TEXT("First"));
	const UQuestlineNode_Step* Second = Find<UQuestlineNode_Step>(Copy->QuestlineEdGraph, TEXT("Second"));
	const UQuestlineNode_Quest* Chapter = Find<UQuestlineNode_Quest>(Copy->QuestlineEdGraph, TEXT("Chapter"));
	if (!First || !Second || !Chapter) { AddError(TEXT("The duplicated questline is missing First, Second, or Chapter")); return false; }
	const UQuestlineNode_Step* Opening = Find<UQuestlineNode_Step>(Chapter->GetInnerGraph(), TEXT("Opening"));
	const UQuestlineNode_Quest* Nested = Find<UQuestlineNode_Quest>(Chapter->GetInnerGraph(), TEXT("Nested"));
	if (!Opening || !Nested) { AddError(TEXT("The duplicated Chapter is missing Opening or Nested")); return false; }

	TestNotEqual(TEXT("the copied First's identity, against the original's"), First->QuestGuid, F.First->QuestGuid);
	TestNotEqual(TEXT("the copied Chapter's identity, against the original's"), Chapter->QuestGuid, F.Chapter->QuestGuid);
	TestStartedBy(*this, TEXT("the copy"), Chapter, First, TEXT("Opening"));
	TestStartedBy(*this, TEXT("the copy"), Chapter, Second, TEXT("Opening"));
	TestStartedBy(*this, TEXT("inside the copy"), Nested, Opening, TEXT("Deep"));
	TestElsewhereKept(*this, TEXT("the copy"), F, Chapter);
	TestStartedBy(*this, TEXT("the original"), F.Chapter, F.First, TEXT("Opening"));
	TestStartedBy(*this, TEXT("the original"), F.Chapter, F.Second, TEXT("Opening"));

	if (!TestTrue(TEXT("the copy compiles"), Compile(Copy))) return false;
	TestCompiledSource(*this, TEXT("the copy"), Copy, Chapter, First);
	TestCompiledSource(*this, TEXT("the copy"), Copy, Chapter, Second);
	TestCompiledSource(*this, TEXT("inside the copy"), Copy, Nested, Opening);
	return true;
}

/** Duplicating one node in code, next to its original, leaves what the original starts alone. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCopy_OneNodeDuplicated, "SimpleQuest.Copy.DuplicatingOneNodeLeavesTheOriginalsAlone",
	QuestNodeCopyTest::Flags)
bool FQuestNodeCopy_OneNodeDuplicated::RunTest(const FString& Parameters)
{
	using namespace QuestNodeCopyTest;

	FCopyFixture F(TEXT("/Temp/QuestCopyOneNode"));
	UQuestlineNode_Step* Copy = DuplicateObject<UQuestlineNode_Step>(F.First, F.Root);
	F.Root->AddNode(Copy, false, false);
	TestNotEqual(TEXT("the copied First's identity, against the original's"), Copy->QuestGuid, F.First->QuestGuid);
	TestStartedBy(*this, TEXT("the original"), F.Chapter, F.First, TEXT("Opening"));

	// Nor does the first copy take the original's place when a second one is made
	DuplicateObject<UQuestlineNode_Step>(F.Second, F.Root);
	TestStartedBy(*this, TEXT("the original, after a second copy"), F.Chapter, F.First, TEXT("Opening"));
	TestStartedBy(*this, TEXT("the original, after a second copy"), F.Chapter, F.Second, TEXT("Opening"));
	return true;
}

#endif


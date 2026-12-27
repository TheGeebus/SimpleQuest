// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Editor.h"
#include "Editor/Transactor.h"
#include "Logging/TokenizedMessage.h"
#include "Misc/AutomationTest.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Objectives/Examples/GoToQuestObjective.h"
#include "Quests/Quest.h"
#include "Tests/QuestGraphFixture.h"
#include "Utilities/QuestlineGraphCompiler.h"

namespace QuestStartNodeTest
{
	using namespace QuestTestFixtures;

	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** The part of every warning about a Start node that doesn't match what's wired in. */
	const TCHAR* const OutOfDate = TEXT("The Start node is out of date.");

	UEdGraphPin* ExecIn(const UQuestlineNodeBase* Node) { return Node->GetPinByRole(EQuestPinRole::ExecIn); }

	void Unwire(const UQuestlineNodeBase* From, const UQuestlineNodeBase* To)
	{
		From->GetPinByRole(EQuestPinRole::AnyOutcomeOut)->BreakLinkTo(ExecIn(To));
	}

	/** Two Steps, First and Second, and a Quest called Chapter that holds two more, Opening and Closing. Each test wires them up. */
	struct FStartFixture : FCompileFixture
	{
		UEdGraph* Root = nullptr;
		UQuestlineNode_Step* First = nullptr;
		UQuestlineNode_Step* Second = nullptr;
		UQuestlineNode_Quest* Chapter = nullptr;
		UQuestlineNode_Entry* Start = nullptr;
		UQuestlineNode_Step* Opening = nullptr;
		UQuestlineNode_Step* Closing = nullptr;

		explicit FStartFixture(const TCHAR* PackageName) : FCompileFixture(PackageName)
		{
			Root = Graph->QuestlineEdGraph;
			First = Find<UQuestlineNode_Step>(Root, TEXT("First"));
			Second = Find<UQuestlineNode_Step>(Root, TEXT("Second"));
			for (UQuestlineNode_Step* Step : { First, Second })
			{
				Step->QuestGuid = FGuid::NewGuid();
				Step->ObjectiveClass = UGoToQuestObjective::StaticClass();   // has an outcome of its own, Reached
				Step->RefreshOutcomePins();
				Wire(Find<UQuestlineNode_Entry>(Root), Step);
			}
			Chapter = Place<UQuestlineNode_Quest>(Root, TEXT("Chapter"));
			Start = Find<UQuestlineNode_Entry>(Chapter->GetInnerGraph());
			Opening = Place<UQuestlineNode_Step>(Chapter->GetInnerGraph(), TEXT("Opening"));
			Closing = Place<UQuestlineNode_Step>(Chapter->GetInnerGraph(), TEXT("Closing"));
		}

		UEdGraphPin* Pin(const TCHAR* Name) const { return Start->FindPin(FName(Name), EGPD_Output); }

		/** The Reached outcome of one of the two Steps. */
		static UEdGraphPin* Reached(const UQuestlineNode_Step* Step)
		{
			TArray<UEdGraphPin*> Outcomes;
			Step->GetPinsByRole(EQuestPinRole::NamedOutcomeOut, Outcomes);
			return Outcomes[0];
		}

		/** Ticks or clears a signal's checkbox in the Start node's details. */
		void SetExposed(const int32 Index, const bool bExposed) const
		{
			FProperty* Property = FindFProperty<FProperty>(UQuestlineNode_Entry::StaticClass(), GET_MEMBER_NAME_CHECKED(UQuestlineNode_Entry, IncomingSignals));
			Start->PreEditChange(Property);
			Start->IncomingSignals[Index].bExposed = bExposed;
			FPropertyChangedEvent Event(Property);
			Start->PostEditChangeProperty(Event);
		}
	};

	/** Checks that a pin on the Start node isn't stale, and that it starts Target and nothing else. */
	void TestStarts(FAutomationTestBase& Test, const FString& When, const FStartFixture& F, const TCHAR* PinName, const UQuestlineNode_Step* Target)
	{
		const UEdGraphPin* Pin = F.Pin(PinName);
		if (!Test.TestNotNull(*FString::Printf(TEXT("%s: the pin '%s'"), *When, PinName), Pin)) return;
		Test.TestFalse(*FString::Printf(TEXT("%s: '%s' is stale"), *When, PinName), Pin->bOrphanedPin);
		Test.TestEqual(*FString::Printf(TEXT("%s: wires on '%s'"), *When, PinName), Pin->LinkedTo.Num(), 1);
		Test.TestTrue(*FString::Printf(TEXT("%s: '%s' starts %s"), *When, PinName, *Target->NodeLabel.ToString()), Pin->LinkedTo.Contains(ExecIn(Target)));
	}

	/** Compiles a questline and returns what the compiler said about Start nodes that are out of date. */
	TArray<FString> CompileAndReadWarnings(FAutomationTestBase& Test, UQuestlineGraph* Questline)
	{
		const TUniquePtr<FQuestlineGraphCompiler> Compiler = ISimpleQuestEditorModule::Get().CreateCompiler();
		Test.TestTrue(TEXT("the questline compiles"), Compiler->Compile(Questline));
		TArray<FString> Warnings;
		for (const TSharedRef<FTokenizedMessage>& Message : Compiler->GetMessages())
		{
			const FString Text = Message->ToText().ToString();
			if (Text.Contains(OutOfDate)) { Warnings.Add(Text); }
		}
		return Warnings;
	}

	/** Checks that compiling gives one warning that mentions each of Parts. */
	void TestWarns(FAutomationTestBase& Test, const FString& Case, UQuestlineGraph* Questline, const TArray<FString>& Parts)
	{
		const TArray<FString> Warnings = CompileAndReadWarnings(Test, Questline);
		if (!Test.TestEqual(*FString::Printf(TEXT("%s: warnings"), *Case), Warnings.Num(), 1)) return;
		for (const FString& Part : Parts)
		{
			Test.TestTrue(*FString::Printf(TEXT("%s: the warning says \"%s\""), *Case, *Part), Warnings[0].Contains(Part));
		}
	}

	void TestDoesNotWarn(FAutomationTestBase& Test, const FString& Case, UQuestlineGraph* Questline)
	{
		Test.TestEqual(*FString::Printf(TEXT("%s: warnings"), *Case), CompileAndReadWarnings(Test, Questline).Num(), 0);
	}
}

/** Renaming a Step renames the pins it has inside the Quests it starts, on the next refresh. Their wires stay, also after an undo and a redo. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartNode_RenamedSource, "SimpleQuest.StartNode.RenamedSourceKeepsItsWire", QuestStartNodeTest::Flags)
bool FQuestStartNode_RenamedSource::RunTest(const FString& Parameters)
{
	using namespace QuestStartNodeTest;
	if (!GEditor || !GEditor->Trans) { AddError(TEXT("No editor transaction buffer, so this test can't check undo and redo")); return false; }

	FStartFixture F(TEXT("/Temp/QuestStartRename"));
	Wire(F.First, F.Chapter);
	StartFromEachSource(F.Chapter, F.Opening);
	TestStarts(*this, TEXT("before"), F, TEXT("Any (First)"), F.Opening);

	F.First->NodeLabel = FText::FromString(TEXT("Prologue"));
	F.Start->ImportOutcomePinsFromParent();
	TestStarts(*this, TEXT("renamed"), F, TEXT("Any (Prologue)"), F.Opening);
	TestFalse(TEXT("renamed: the Start node has a stale pin"), F.Start->HasStalePins());

	if (!TestTrue(TEXT("the undo ran"), GEditor->UndoTransaction())) return false;
	TestStarts(*this, TEXT("undone"), F, TEXT("Any (First)"), F.Opening);
	if (!TestTrue(TEXT("the redo ran"), GEditor->RedoTransaction())) return false;
	TestStarts(*this, TEXT("redone"), F, TEXT("Any (Prologue)"), F.Opening);
	return true;
}

/** Two Steps that trade names trade their pins' names too. Each pin goes on starting what it started. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartNode_SwappedNames, "SimpleQuest.StartNode.SourcesThatSwapNamesKeepTheirWires", QuestStartNodeTest::Flags)
bool FQuestStartNode_SwappedNames::RunTest(const FString& Parameters)
{
	using namespace QuestStartNodeTest;

	FStartFixture F(TEXT("/Temp/QuestStartSwap"));
	Wire(F.First, F.Chapter);
	Wire(F.Second, F.Chapter);
	F.Start->ImportOutcomePinsFromParent();
	F.Pin(TEXT("Any (First)"))->MakeLinkTo(ExecIn(F.Opening));
	F.Pin(TEXT("Any (Second)"))->MakeLinkTo(ExecIn(F.Closing));

	Swap(F.First->NodeLabel, F.Second->NodeLabel);
	F.Start->ImportOutcomePinsFromParent();
	TestStarts(*this, TEXT("swapped"), F, TEXT("Any (Second)"), F.Opening);
	TestStarts(*this, TEXT("swapped"), F, TEXT("Any (First)"), F.Closing);
	return true;
}

/**
 * A Step can take over the name of one that no longer starts the Quest. Its pin takes the name too and keeps its own wire. The old pin goes
 * stale with the wire it had, so that wire starts nothing the designer didn't ask for.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartNode_ReusedName, "SimpleQuest.StartNode.ReusedNameDoesNotTakeOverTheOldWire", QuestStartNodeTest::Flags)
bool FQuestStartNode_ReusedName::RunTest(const FString& Parameters)
{
	using namespace QuestStartNodeTest;

	FStartFixture F(TEXT("/Temp/QuestStartReuse"));
	Wire(F.First, F.Chapter);
	Wire(F.Second, F.Chapter);
	F.Start->ImportOutcomePinsFromParent();
	F.Pin(TEXT("Any (First)"))->MakeLinkTo(ExecIn(F.Opening));
	F.Pin(TEXT("Any (Second)"))->MakeLinkTo(ExecIn(F.Closing));

	Unwire(F.First, F.Chapter);
	F.First->NodeLabel = FText::FromString(TEXT("Retired"));
	F.Second->NodeLabel = FText::FromString(TEXT("First"));
	F.Start->ImportOutcomePinsFromParent();
	TestStarts(*this, TEXT("renamed"), F, TEXT("Any (First)"), F.Closing);

	const UEdGraphPin* OldPin = nullptr;
	for (const UEdGraphPin* Link : ExecIn(F.Opening)->LinkedTo) { OldPin = Link; }
	if (!TestNotNull(TEXT("the old pin, still wired to Opening"), OldPin)) return false;
	TestTrue(TEXT("the old pin is stale"), OldPin->bOrphanedPin);
	return true;
}

/**
 * A pin for one outcome only says which Step it's for when two Steps have that outcome, so its name changes as the second one comes and goes.
 * Its wire stays, whether the change is a refresh or a checkbox in the details.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartNode_SharedOutcome, "SimpleQuest.StartNode.SecondSourceWithTheSameOutcomeLeavesTheWire", QuestStartNodeTest::Flags)
bool FQuestStartNode_SharedOutcome::RunTest(const FString& Parameters)
{
	using namespace QuestStartNodeTest;

	FStartFixture F(TEXT("/Temp/QuestStartOutcome"));
	F.Reached(F.First)->MakeLinkTo(ExecIn(F.Chapter));
	StartFromEachSource(F.Chapter, F.Opening);
	TestStarts(*this, TEXT("one source"), F, TEXT("Reached"), F.Opening);

	F.Reached(F.Second)->MakeLinkTo(ExecIn(F.Chapter));
	F.Start->ImportOutcomePinsFromParent();
	TestStarts(*this, TEXT("two sources"), F, TEXT("Reached (First)"), F.Opening);
	TestNotNull(TEXT("two sources: the pin 'Reached (Second)'"), F.Pin(TEXT("Reached (Second)")));

	F.SetExposed(1, false);
	TestStarts(*this, TEXT("checkbox cleared"), F, TEXT("Reached"), F.Opening);
	F.SetExposed(1, true);
	TestStarts(*this, TEXT("checkbox ticked"), F, TEXT("Reached (First)"), F.Opening);

	F.Reached(F.Second)->BreakLinkTo(ExecIn(F.Chapter));
	F.Start->ImportOutcomePinsFromParent();
	TestStarts(*this, TEXT("one source again"), F, TEXT("Reached"), F.Opening);
	TestFalse(TEXT("one source again: the Start node has a stale pin"), F.Start->HasStalePins());
	return true;
}

/** The compiler warns when a Quest is wired to other Steps than its Start node has pins for, and stops once that's put right. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartNode_Rewired, "SimpleQuest.StartNode.CompilerWarnsWhenTheWiresInHaveChanged", QuestStartNodeTest::Flags)
bool FQuestStartNode_Rewired::RunTest(const FString& Parameters)
{
	using namespace QuestStartNodeTest;
	AddExpectedMessagePlain(OutOfDate, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);

	FStartFixture F(TEXT("/Temp/QuestStartRewired"));
	Wire(F.First, F.Chapter);
	StartFromEachSource(F.Chapter, F.Opening);
	TestDoesNotWarn(*this, TEXT("as wired at first"), F.Graph);

	Unwire(F.First, F.Chapter);
	Wire(F.Second, F.Chapter);
	TestWarns(*this, TEXT("wired to Second instead"), F.Graph, { TEXT("Pin 'Any (First)' never fires"), TEXT("'Second' is wired in but has no pin") });

	Wire(F.First, F.Chapter);
	TestWarns(*this, TEXT("wired to both"), F.Graph, { TEXT("'Second' is wired in but has no pin") });

	F.Start->ImportOutcomePinsFromParent();
	TestDoesNotWarn(*this, TEXT("refreshed, with the new pin left unwired"), F.Graph);

	// The warning calls a pin what the node calls it, also when that takes the Step's name
	Unwire(F.First, F.Chapter);
	Unwire(F.Second, F.Chapter);
	F.Reached(F.First)->MakeLinkTo(ExecIn(F.Chapter));
	F.Reached(F.Second)->MakeLinkTo(ExecIn(F.Chapter));
	F.Start->ImportOutcomePinsFromParent();
	F.Pin(TEXT("Reached (First)"))->MakeLinkTo(ExecIn(F.Opening));
	F.Reached(F.First)->BreakLinkTo(ExecIn(F.Chapter));
	TestWarns(*this, TEXT("one of two with the same outcome unwired"), F.Graph, { TEXT("Pin 'Reached (First)' never fires") });
	return true;
}

/** The compiler has nothing to say when every wired pin can fire, or when Entered starts something whatever the source. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartNode_NoFalseWarnings, "SimpleQuest.StartNode.CompilerAcceptsPinsThatCanFire", QuestStartNodeTest::Flags)
bool FQuestStartNode_NoFalseWarnings::RunTest(const FString& Parameters)
{
	using namespace QuestStartNodeTest;

	// A pin for any outcome fires for each one, so it's right for a wire that only carries Reached
	{
		FStartFixture F(TEXT("/Temp/QuestStartAny"));
		Wire(F.First, F.Chapter);
		StartFromEachSource(F.Chapter, F.Opening);
		Unwire(F.First, F.Chapter);
		F.Reached(F.First)->MakeLinkTo(ExecIn(F.Chapter));
		TestDoesNotWarn(*this, TEXT("a pin for any outcome, a wire for one"), F.Graph);
	}

	// And a pin for Reached is right for a wire that carries every outcome
	{
		FStartFixture F(TEXT("/Temp/QuestStartOne"));
		F.Reached(F.First)->MakeLinkTo(ExecIn(F.Chapter));
		StartFromEachSource(F.Chapter, F.Opening);
		F.Reached(F.First)->BreakLinkTo(ExecIn(F.Chapter));
		Wire(F.First, F.Chapter);
		TestDoesNotWarn(*this, TEXT("a pin for one outcome, a wire for any"), F.Graph);
	}

	// Second has no pin, but Entered starts Closing for it
	{
		FStartFixture F(TEXT("/Temp/QuestStartEntered"));
		Wire(F.First, F.Chapter);
		StartFromEachSource(F.Chapter, F.Opening);
		Wire(F.Start, F.Closing);
		Wire(F.Second, F.Chapter);
		TestDoesNotWarn(*this, TEXT("a source without a pin, and Entered wired"), F.Graph);
	}
	return true;
}

/**
 * A linked questline's Start node finds what starts it, also when the Linked Questline node is inside a Quest. A copy of the questline that
 * links it brings a source of its own, which the Start node has no pin for until it's refreshed. The compiler says so for the copy only.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartNode_Linked, "SimpleQuest.StartNode.LinkedQuestlineFindsItsSourcesInsideAQuest", QuestStartNodeTest::Flags)
bool FQuestStartNode_Linked::RunTest(const FString& Parameters)
{
	using namespace QuestStartNodeTest;
	AddExpectedMessagePlain(OutOfDate, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	FCompileFixture Child(TEXT("/Temp/QuestStartChild"));
	Child.Graph->Rename(TEXT("QL_StartNodeChild"));
	FStartFixture Parent(TEXT("/Temp/QuestStartParent"));
	Wire(Parent.First, Parent.Chapter);
	Wire(Parent.Start, Parent.Opening);
	UQuestlineNode_LinkedQuestline* Link = Place<UQuestlineNode_LinkedQuestline>(Parent.Chapter->GetInnerGraph(), TEXT("Link"));
	Link->LinkedGraph = Child.Graph;
	Wire(Parent.Opening, Link);

	UQuestlineNode_Entry* ChildStart = Find<UQuestlineNode_Entry>(Child.Graph->QuestlineEdGraph);
	ChildStart->ImportOutcomePinsFromParent();
	UEdGraphPin* Pin = ChildStart->FindPin(FName(TEXT("Any (Opening)")), EGPD_Output);
	if (!TestNotNull(TEXT("the child's pin for Opening, which is inside a Quest in the parent"), Pin)) return false;
	Pin->MakeLinkTo(ExecIn(Find<UQuestlineNode_Step>(Child.Graph->QuestlineEdGraph, TEXT("First"))));
	TestDoesNotWarn(*this, TEXT("the parent"), Parent.Graph);

	UQuestlineGraph* Copy = Parent.Duplicate(TEXT("/Temp/QuestStartParentCopy"), TEXT("QL_StartNodeParentCopy"));
	if (!TestNotNull(TEXT("the parent's copy"), Copy)) return false;
	TestWarns(*this, TEXT("the parent's copy"), Copy, { TEXT("'Opening' is wired in but has no pin") });
	TestDoesNotWarn(*this, TEXT("the parent, with a copy beside it"), Parent.Graph);
	return true;
}

#endif


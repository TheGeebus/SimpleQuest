// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Logging/TokenizedMessage.h"
#include "Misc/AutomationTest.h"
#include "Nodes/Groups/QuestlineNode_PrerequisiteRuleEntry.h"
#include "Nodes/Groups/QuestlineNode_PrerequisiteRuleExit.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Objectives/Examples/GoToQuestObjective.h"
#include "Quests/Quest.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Tests/AutomationCommon.h"
#include "Tests/QuestGraphFixture.h"
#include "Utilities/QuestLifecycleQuery.h"
#include "Utilities/QuestlineGraphCompiler.h"
#include "Utilities/ScopedFixtureGameplayTags.h"

namespace QuestStartNodeTest
{
	using namespace QuestTestFixtures;

	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** The part of every warning about a Start node that doesn't match what's wired in. */
	const TCHAR* const OutOfDate = TEXT("The Start node is out of date.");

	UEdGraphPin* ExecIn(const UQuestlineNodeBase* Node) { return Node->GetPinByRole(EQuestPinRole::ExecIn); }
	UEdGraphPin* PrereqIn(const UQuestlineNodeBase* Node) { return Node->GetPinByRole(EQuestPinRole::PrereqIn); }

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

	/** Adds a node without a label to a graph. SetUp gives it the tag it needs before its pins are made. */
	template<typename T>
	T* PlaceUnlabeled(UEdGraph* Graph, TFunctionRef<void(T*)> SetUp)
	{
		T* Node = NewObject<T>(Graph, NAME_None, RF_Transactional);
		Node->CreateNewGuid();
		SetUp(Node);
		Node->AllocateDefaultPins();
		Graph->AddNode(Node, false, false);
		return Node;
	}

	/** Compiles a questline for a test that plays it. */
	bool CompileToPlay(FAutomationTestBase& Test, UQuestlineGraph* Questline)
	{
		return Test.TestTrue(TEXT("the questline compiles"), ISimpleQuestEditorModule::Get().CreateCompiler()->Compile(Questline));
	}

	/** A game that plays compiled questlines. A quest goes by its path, such as "QL_StartPin.Chapter.Opening". */
	struct FPlay
	{
		FTestWorldWrapper World;
		UWorldStateSubsystem* WorldState = nullptr;
		UQuestStateSubsystem* QuestState = nullptr;

		bool Start(FAutomationTestBase& Test, UQuestlineGraph* Questline)
		{
			if (!Test.TestTrue(TEXT("the test world starts play"), World.CreateTestWorld(EWorldType::Game) && World.BeginPlayInTestWorld())) return false;
			const UGameInstance* GameInstance = World.GetTestWorld()->GetGameInstance();
			WorldState = GameInstance->GetSubsystem<UWorldStateSubsystem>();
			QuestState = GameInstance->GetSubsystem<UQuestStateSubsystem>();
			USimpleQuestBlueprintLibrary::StartQuestline(World.GetTestWorld(), Questline);
			return true;
		}

		static FGameplayTag Quest(const FString& Path) { return FGameplayTag::RequestGameplayTag(FName(*(TEXT("SimpleQuest.Questline.") + Path)), false); }
		static FGameplayTag ReachedTag() { return FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Reached")); }

		/** Completes a quest with Reached, as its objective would. Its prerequisites still gate it, unless this is forced. */
		void Finish(const FString& Path, const bool bForce = false) const { USimpleQuestBlueprintLibrary::ResolveQuest(World.GetTestWorld(), Quest(Path), ReachedTag(), bForce); }

		bool IsLive(const FString& Path) const      { return FQuestLifecycleQuery::IsLive(WorldState, Quest(Path)); }
		bool IsCompleted(const FString& Path) const { return FQuestLifecycleQuery::IsCompleted(WorldState, Quest(Path)); }

		/** Whether the prerequisites this quest was compiled with are met right now. */
		bool IsMet(const UQuestlineGraph* Questline, const FString& Path) const
		{
			const UQuestNodeBase* Node = Questline->GetCompiledNodes().FindRef(Quest(Path).GetTagName());
			return Node && Node->GetPrerequisiteStatus(WorldState, QuestState).bSatisfied;
		}
	};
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

	if (!TestTrue(TEXT("the undo ran"), UndoWithoutToast())) return false;
	TestStarts(*this, TEXT("undone"), F, TEXT("Any (First)"), F.Opening);
	if (!TestTrue(TEXT("the redo ran"), RedoWithoutToast())) return false;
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

/**
 * A Start node's pin works as a prerequisite, and it goes by the source and the outcome it's named after. A Step that waits for one starts
 * right away and completes once that source has led into its Quest, not when another one has.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartNode_PinAsPrerequisite, "SimpleQuest.StartNode.PinWorksAsAPrerequisite", QuestStartNodeTest::Flags)
bool FQuestStartNode_PinAsPrerequisite::RunTest(const FString& Parameters)
{
	using namespace QuestStartNodeTest;

	struct FCase { const TCHAR* Pin; bool bByOutcome; };
	for (const FCase& Case : { FCase{ TEXT("Reached (First)"), true }, FCase{ TEXT("Any (First)"), false } })
	{
		FStartFixture F(Case.bByOutcome ? TEXT("/Temp/QuestStartPrerequisiteReached") : TEXT("/Temp/QuestStartPrerequisiteAny"));
		F.Graph->Rename(TEXT("QL_StartPin"));
		for (const UQuestlineNode_Step* Source : { F.First, F.Second })
		{
			if (Case.bByOutcome) { F.Reached(Source)->MakeLinkTo(ExecIn(F.Chapter)); }
			else { Wire(Source, F.Chapter); }
		}
		F.Start->ImportOutcomePinsFromParent();
		if (!TestNotNull(*FString::Printf(TEXT("the pin '%s'"), Case.Pin), F.Pin(Case.Pin))) return false;
		Wire(F.Start, F.Opening);
		F.Pin(Case.Pin)->MakeLinkTo(PrereqIn(F.Opening));

		FPlay Play;
		if (!CompileToPlay(*this, F.Graph) || !Play.Start(*this, F.Graph)) return false;
		const FString Opening = TEXT("QL_StartPin.Chapter.Opening");
		Play.Finish(TEXT("QL_StartPin.Second"));
		TestTrue(*FString::Printf(TEXT("'%s', after Second: Opening is Live"), Case.Pin), Play.IsLive(Opening));
		TestFalse(*FString::Printf(TEXT("'%s', after Second: Opening's prerequisite is met"), Case.Pin), Play.IsMet(F.Graph, Opening));
		Play.Finish(Opening);
		TestFalse(*FString::Printf(TEXT("'%s', after Second: Opening completed"), Case.Pin), Play.IsCompleted(Opening));

		Play.Finish(TEXT("QL_StartPin.First"));
		TestTrue(*FString::Printf(TEXT("'%s', after First: Opening's prerequisite is met"), Case.Pin), Play.IsMet(F.Graph, Opening));
		TestTrue(*FString::Printf(TEXT("'%s', after First: the completion that waited went through"), Case.Pin), Play.IsCompleted(Opening));
	}
	return true;
}

/** Two of a Start node's pins can come from one source and differ only in the outcome. A prerequisite on one isn't met by the other. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartNode_PinPrerequisiteOutcome, "SimpleQuest.StartNode.PinPrerequisiteGoesByTheOutcome", QuestStartNodeTest::Flags)
bool FQuestStartNode_PinPrerequisiteOutcome::RunTest(const FString& Parameters)
{
	using namespace QuestStartNodeTest;
	const FGameplayTag Killed = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.TargetKilled"));

	// Fork can end with either outcome, and both lead into Chapter
	FStartFixture F(TEXT("/Temp/QuestStartOutcomes"));
	F.Graph->Rename(TEXT("QL_StartPinOutcomes"));
	UQuestlineNode_Quest* Fork = Place<UQuestlineNode_Quest>(F.Root, TEXT("Fork"));
	Wire(Find<UQuestlineNode_Entry>(F.Root), Fork);
	const TCHAR* Labels[] = { TEXT("Arrive"), TEXT("Fight") };
	const FGameplayTag Outcomes[] = { FPlay::ReachedTag(), Killed };
	for (int32 i = 0; i < 2; ++i)
	{
		UQuestlineNode_Step* Step = Place<UQuestlineNode_Step>(Fork->GetInnerGraph(), Labels[i]);
		Wire(Find<UQuestlineNode_Entry>(Fork->GetInnerGraph()), Step);
		Wire(Step, PlaceUnlabeled<UQuestlineNode_Exit>(Fork->GetInnerGraph(), [&Outcomes, i](auto* Node) { Node->OutcomeTag = Outcomes[i]; }));
	}
	Fork->RefreshPinsFromData();
	TArray<UEdGraphPin*> ForkOutcomes;
	Fork->GetPinsByRole(EQuestPinRole::NamedOutcomeOut, ForkOutcomes);
	if (!TestEqual(TEXT("Fork's outcomes"), ForkOutcomes.Num(), 2)) return false;
	for (UEdGraphPin* Outcome : ForkOutcomes) { Outcome->MakeLinkTo(ExecIn(F.Chapter)); }
	F.Start->ImportOutcomePinsFromParent();
	if (!TestNotNull(TEXT("the pin 'Reached'"), F.Pin(TEXT("Reached")))) return false;
	Wire(F.Start, F.Opening);
	F.Pin(TEXT("Reached"))->MakeLinkTo(PrereqIn(F.Opening));

	FPlay Play;
	if (!CompileToPlay(*this, F.Graph) || !Play.Start(*this, F.Graph)) return false;
	const FString Opening = TEXT("QL_StartPinOutcomes.Chapter.Opening");
	USimpleQuestBlueprintLibrary::ResolveQuest(Play.World.GetTestWorld(), Play.Quest(TEXT("QL_StartPinOutcomes.Fork")), Killed);
	if (!TestTrue(TEXT("Fork ended with Target Killed: Opening is Live"), Play.IsLive(Opening))) return false;
	TestFalse(TEXT("Fork ended with Target Killed: Opening's prerequisite is met"), Play.IsMet(F.Graph, Opening));
	Play.Finish(TEXT("QL_StartPinOutcomes.Fork"), true);
	TestTrue(TEXT("Fork ended with Reached: Opening's prerequisite is met"), Play.IsMet(F.Graph, Opening));
	return true;
}

/**
 * With Resettable Replay on, a prerequisite on a Start pin waits for the new run when its Quest starts over, and so does a rule built on one.
 * The rule already stops being met when the last run is reset. A load in the new run changes nothing. With it off, both stay met.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartNode_PinPrerequisiteReplayed, "SimpleQuest.StartNode.PinPrerequisiteForgetsTheLastRun", QuestStartNodeTest::Flags)
bool FQuestStartNode_PinPrerequisiteReplayed::RunTest(const FString& Parameters)
{
	using namespace QuestStartNodeTest;
	FGameplayTag Rule;
	const FScopedFixtureGameplayTags RuleTag(TEXT("SimpleQuest"), TEXT("SimpleQuest"), { { Rule, TEXT("SimpleQuest.PrereqRule.StartPinFixture") } });

	for (const bool bResettable : { true, false })
	{
		const FString Case = FString::Printf(TEXT("Resettable Replay %s: "), bResettable ? TEXT("on") : TEXT("off"));
		FStartFixture F(bResettable ? TEXT("/Temp/QuestStartReplayedReset") : TEXT("/Temp/QuestStartReplayedKept"));
		F.Graph->Rename(TEXT("QL_StartPin"));
		F.Chapter->ResettableReplay = bResettable ? EResettableReplay::Enabled : EResettableReplay::Disabled;
		F.Reached(F.First)->MakeLinkTo(ExecIn(F.Chapter));
		F.Reached(F.Second)->MakeLinkTo(ExecIn(F.Chapter));
		F.Start->ImportOutcomePinsFromParent();
		UEdGraphPin* FromFirst = F.Pin(TEXT("Reached (First)"));
		if (!TestNotNull(TEXT("the pin 'Reached (First)'"), FromFirst)) return false;
		Wire(F.Start, F.Opening);
		FromFirst->MakeLinkTo(PrereqIn(F.Opening));
		FromFirst->MakeLinkTo(PrereqIn(PlaceUnlabeled<UQuestlineNode_PrerequisiteRuleEntry>(F.Chapter->GetInnerGraph(), [&Rule](auto* Node) { Node->GroupTag = Rule; })));
		Wire(F.Opening, PlaceUnlabeled<UQuestlineNode_Exit>(F.Chapter->GetInnerGraph(), [](auto* Node) { Node->OutcomeTag = FPlay::ReachedTag(); }));

		FPlay Play;
		if (!CompileToPlay(*this, F.Graph) || !Play.Start(*this, F.Graph)) return false;
		const FString Chapter = TEXT("QL_StartPin.Chapter");
		const FString Opening = TEXT("QL_StartPin.Chapter.Opening");
		TestFalse(*(Case + TEXT("the rule is met before anything led into Chapter")), Play.WorldState->HasFact(Rule));
		Play.Finish(TEXT("QL_StartPin.First"));
		TestTrue(*(Case + TEXT("first run: Opening's prerequisite is met")), Play.IsMet(F.Graph, Opening));
		TestTrue(*(Case + TEXT("first run: the rule is met")), Play.WorldState->HasFact(Rule));
		Play.Finish(Chapter);
		if (!TestFalse(*(Case + TEXT("Chapter is still Live after its first run")), Play.IsLive(Chapter))) return false;

		USimpleQuestBlueprintLibrary::ResetQuestRunState(Play.World.GetTestWorld(), Play.Quest(Chapter));
		TestEqual(*(Case + TEXT("the last run is reset: the rule is met")), Play.WorldState->HasFact(Rule), !bResettable);

		Play.Finish(TEXT("QL_StartPin.Second"));
		if (!TestTrue(*(Case + TEXT("second run: Opening is Live")), Play.IsLive(Opening))) return false;
		TestEqual(*(Case + TEXT("second run, from Second: Opening's prerequisite is met")), Play.IsMet(F.Graph, Opening), !bResettable);
		TestEqual(*(Case + TEXT("second run, from Second: the rule is met")), Play.WorldState->HasFact(Rule), !bResettable);

		const FSimpleQuestSaveSnapshot Save = USimpleQuestBlueprintLibrary::CaptureQuestState(Play.World.GetTestWorld());
		USimpleQuestBlueprintLibrary::RestoreQuestState(Play.World.GetTestWorld(), Save);
		TestEqual(*(Case + TEXT("second run, after a load: Opening's prerequisite is met")), Play.IsMet(F.Graph, Opening), !bResettable);
		TestEqual(*(Case + TEXT("second run, after a load: the rule is met")), Play.WorldState->HasFact(Rule), !bResettable);

		Play.Finish(TEXT("QL_StartPin.First"), true);
		TestTrue(*(Case + TEXT("second run, once First led in too: Opening's prerequisite is met")), Play.IsMet(F.Graph, Opening));
		TestTrue(*(Case + TEXT("second run, once First led in too: the rule is met")), Play.WorldState->HasFact(Rule));

		// Nobody resets the next two runs. Starting Chapter again does.
		Play.Finish(Chapter);
		Play.Finish(TEXT("QL_StartPin.Second"), true);
		if (!TestTrue(*(Case + TEXT("third run: Opening is Live")), Play.IsLive(Opening))) return false;
		TestEqual(*(Case + TEXT("third run, from Second: Opening's prerequisite is met")), Play.IsMet(F.Graph, Opening), !bResettable);
		TestEqual(*(Case + TEXT("third run, from Second: the rule is met")), Play.WorldState->HasFact(Rule), !bResettable);
		Play.Finish(Chapter);
		Play.Finish(TEXT("QL_StartPin.First"), true);
		TestTrue(*(Case + TEXT("fourth run, from First: Opening's prerequisite is met")), Play.IsMet(F.Graph, Opening));
		TestTrue(*(Case + TEXT("fourth run, from First: the rule is met")), Play.WorldState->HasFact(Rule));
	}
	return true;
}

/**
 * Entered works as a prerequisite too, straight from its pin or through a rule. A Quest that waits for it starts even if it is all there is
 * to start inside its own Quest, which isn't Live until something inside it is.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartNode_EnteredAsPrerequisite, "SimpleQuest.StartNode.EnteredWorksAsAPrerequisite", QuestStartNodeTest::Flags)
bool FQuestStartNode_EnteredAsPrerequisite::RunTest(const FString& Parameters)
{
	using namespace QuestStartNodeTest;
	FGameplayTag Rule;
	const FScopedFixtureGameplayTags RuleTag(TEXT("SimpleQuest"), TEXT("SimpleQuest"), { { Rule, TEXT("SimpleQuest.PrereqRule.StartPinFixture") } });
	const auto SetRule = [&Rule](auto* Node) { Node->GroupTag = Rule; };

	for (const bool bByRule : { false, true })
	{
		const FString Case = bByRule ? TEXT("through a rule: ") : TEXT("from the pin: ");
		FStartFixture F(bByRule ? TEXT("/Temp/QuestStartEnteredRule") : TEXT("/Temp/QuestStartEnteredPin"));
		F.Graph->Rename(TEXT("QL_StartPin"));
		Wire(F.First, F.Chapter);

		// Chapter starts Section and nothing else, and Section starts Scene
		UEdGraph* Inside = F.Chapter->GetInnerGraph();
		UQuestlineNode_Quest* Section = Place<UQuestlineNode_Quest>(Inside, TEXT("Section"));
		Wire(F.Start, Section);
		Wire(Find<UQuestlineNode_Entry>(Section->GetInnerGraph()), Place<UQuestlineNode_Step>(Section->GetInnerGraph(), TEXT("Scene")));
		if (bByRule)
		{
			F.Pin(TEXT("Entered"))->MakeLinkTo(PrereqIn(PlaceUnlabeled<UQuestlineNode_PrerequisiteRuleEntry>(Inside, SetRule)));
			PlaceUnlabeled<UQuestlineNode_PrerequisiteRuleExit>(Inside, SetRule)->GetPinByRole(EQuestPinRole::PrereqOut)->MakeLinkTo(PrereqIn(Section));
		}
		else
		{
			F.Pin(TEXT("Entered"))->MakeLinkTo(PrereqIn(Section));
		}

		FPlay Play;
		if (!CompileToPlay(*this, F.Graph) || !Play.Start(*this, F.Graph)) return false;
		const FString Chapter = TEXT("QL_StartPin.Chapter");
		TestFalse(*(Case + TEXT("before anything led into Chapter: Section's prerequisite is met")), Play.IsMet(F.Graph, Chapter + TEXT(".Section")));
		Play.Finish(TEXT("QL_StartPin.First"));
		TestTrue(*(Case + TEXT("after First: Section's prerequisite is met")), Play.IsMet(F.Graph, Chapter + TEXT(".Section")));
		TestTrue(*(Case + TEXT("after First: Scene is Live")), Play.IsLive(Chapter + TEXT(".Section.Scene")));
		TestTrue(*(Case + TEXT("after First: Chapter is Live")), Play.IsLive(Chapter));
	}
	return true;
}

/**
 * A rule built on Entered stays met after the Quest or the questline has ended. With Resettable Replay on, it stops being met when the last run
 * is reset, or when a questline around the Quest starts over, and is met again once the new run gets there.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartNode_EnteredReplayed, "SimpleQuest.StartNode.EnteredForgetsTheLastRun", QuestStartNodeTest::Flags)
bool FQuestStartNode_EnteredReplayed::RunTest(const FString& Parameters)
{
	using namespace QuestStartNodeTest;
	FGameplayTag QuestlineRule, ChapterRule;
	const FScopedFixtureGameplayTags RuleTags(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
		{ { QuestlineRule, TEXT("SimpleQuest.PrereqRule.StartPinQuestline") }, { ChapterRule, TEXT("SimpleQuest.PrereqRule.StartPinChapter") } });

	for (const bool bResettable : { true, false })
	{
		const FString Case = FString::Printf(TEXT("Resettable Replay %s: "), bResettable ? TEXT("on") : TEXT("off"));
		FStartFixture F(bResettable ? TEXT("/Temp/QuestStartEnteredReset") : TEXT("/Temp/QuestStartEnteredKept"));
		F.Graph->Rename(TEXT("QL_StartPin"));
		// The questline's own setting is private, so it's set the way the details panel does it
		const FProperty* Setting = FindFProperty<FProperty>(UQuestlineGraph::StaticClass(), TEXT("ResettableReplay"));
		*Setting->ContainerPtrToValuePtr<EResettableReplay>(F.Graph) = bResettable ? EResettableReplay::Enabled : EResettableReplay::Disabled;
		Wire(F.First, F.Chapter);
		Wire(F.Start, F.Opening);
		const auto WithReached = [](auto* Node) { Node->OutcomeTag = FPlay::ReachedTag(); };
		Wire(F.Opening, PlaceUnlabeled<UQuestlineNode_Exit>(F.Chapter->GetInnerGraph(), WithReached));
		Wire(F.Chapter, PlaceUnlabeled<UQuestlineNode_Exit>(F.Root, WithReached));
		const auto BuildRule = [](const UQuestlineNode_Entry* Start, const FGameplayTag& Rule)
		{
			Start->FindPin(TEXT("Entered"), EGPD_Output)->MakeLinkTo(
				PrereqIn(PlaceUnlabeled<UQuestlineNode_PrerequisiteRuleEntry>(Start->GetGraph(), [&Rule](auto* Node) { Node->GroupTag = Rule; })));
		};
		BuildRule(Find<UQuestlineNode_Entry>(F.Root), QuestlineRule);
		BuildRule(F.Start, ChapterRule);

		FPlay Play;
		if (!CompileToPlay(*this, F.Graph) || !Play.Start(*this, F.Graph)) return false;
		const FString Questline = TEXT("QL_StartPin");
		const FString Chapter = TEXT("QL_StartPin.Chapter");
		TestTrue(*(Case + TEXT("started: the questline's rule is met")), Play.WorldState->HasFact(QuestlineRule));
		TestFalse(*(Case + TEXT("started: Chapter's rule is met")), Play.WorldState->HasFact(ChapterRule));
		Play.Finish(TEXT("QL_StartPin.First"));
		TestTrue(*(Case + TEXT("after First: Chapter's rule is met")), Play.WorldState->HasFact(ChapterRule));

		// Second is the only other thing running, so the questline ends when Chapter does
		Play.Finish(TEXT("QL_StartPin.Second"));
		Play.Finish(Chapter);
		if (!TestFalse(*(Case + TEXT("Chapter is still Live after its first run")), Play.IsLive(Chapter))) return false;
		if (!TestFalse(*(Case + TEXT("the questline is still Live after its first run")), Play.IsLive(Questline))) return false;
		TestTrue(*(Case + TEXT("both have ended: Chapter's rule is met")), Play.WorldState->HasFact(ChapterRule));
		TestTrue(*(Case + TEXT("both have ended: the questline's rule is met")), Play.WorldState->HasFact(QuestlineRule));

		USimpleQuestBlueprintLibrary::ResetQuestRunState(Play.World.GetTestWorld(), Play.Quest(Questline));
		TestEqual(*(Case + TEXT("the questline's last run is reset: its rule is met")), Play.WorldState->HasFact(QuestlineRule), !bResettable);
		TestTrue(*(Case + TEXT("the questline's last run is reset: Chapter's rule is met")), Play.WorldState->HasFact(ChapterRule));

		USimpleQuestBlueprintLibrary::StartQuestline(Play.World.GetTestWorld(), F.Graph);
		TestTrue(*(Case + TEXT("started again: the questline's rule is met")), Play.WorldState->HasFact(QuestlineRule));
		TestEqual(*(Case + TEXT("started again: Chapter's rule is met")), Play.WorldState->HasFact(ChapterRule), !bResettable);
		Play.Finish(TEXT("QL_StartPin.First"), true);
		TestTrue(*(Case + TEXT("second run, after First: Chapter's rule is met")), Play.WorldState->HasFact(ChapterRule));
	}
	return true;
}

/**
 * The Start pins in a linked questline work wherever it's linked, two levels down included: the ones inside its Quests, which name a source
 * in the same questline, and the ones on its own Start node, which name a source in the questline that links it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartNode_PinsInALinkedQuestline, "SimpleQuest.StartNode.PinsWorkInALinkedQuestline", QuestStartNodeTest::Flags)
bool FQuestStartNode_PinsInALinkedQuestline::RunTest(const FString& Parameters)
{
	using namespace QuestStartNodeTest;
	const auto LinkIn = [](UEdGraph* Graph, UQuestlineGraph* Linked)
	{
		UQuestlineNode_LinkedQuestline* Link = Place<UQuestlineNode_LinkedQuestline>(Graph, TEXT("Link"));
		Link->LinkedGraph = Linked;
		return Link;
	};

	// Chapter starts Opening from First. Closing starts right away and waits for First.
	FStartFixture Child(TEXT("/Temp/QuestStartPinsChild"));
	Child.Graph->Rename(TEXT("QL_StartPinChild"));
	Child.Reached(Child.First)->MakeLinkTo(ExecIn(Child.Chapter));
	StartFromEachSource(Child.Chapter, Child.Opening);
	Wire(Child.Start, Child.Closing);
	Child.Pin(TEXT("Reached"))->MakeLinkTo(PrereqIn(Child.Closing));

	// In the questline that links it, Gate and Side lead into it. Gate starts Extra, and First waits for Gate.
	FCompileFixture Parent(TEXT("/Temp/QuestStartPinsParent"));
	Parent.Graph->Rename(TEXT("QL_StartPinParent"));
	UEdGraph* ParentRoot = Parent.Graph->QuestlineEdGraph;
	UQuestlineNode_LinkedQuestline* Link = LinkIn(ParentRoot, Child.Graph);
	for (const TCHAR* Label : { TEXT("Gate"), TEXT("Side") })
	{
		UQuestlineNode_Step* Source = Place<UQuestlineNode_Step>(ParentRoot, Label);
		Source->ObjectiveClass = UGoToQuestObjective::StaticClass();
		Source->RefreshOutcomePins();
		Wire(Find<UQuestlineNode_Entry>(ParentRoot), Source);
		FStartFixture::Reached(Source)->MakeLinkTo(ExecIn(Link));
	}

	UQuestlineNode_Entry* ChildStart = Find<UQuestlineNode_Entry>(Child.Root);
	UQuestlineNode_Step* Extra = Place<UQuestlineNode_Step>(Child.Root, TEXT("Extra"));
	ChildStart->ImportOutcomePinsFromParent();
	UEdGraphPin* FromGate = ChildStart->FindPin(FName(TEXT("Reached (Gate)")), EGPD_Output);
	if (!TestNotNull(TEXT("the linked questline's pin for Gate"), FromGate)) return false;
	FromGate->MakeLinkTo(ExecIn(Extra));
	FromGate->MakeLinkTo(PrereqIn(Child.First));

	FCompileFixture Top(TEXT("/Temp/QuestStartPinsTop"));
	Top.Graph->Rename(TEXT("QL_StartPinTop"));
	Wire(Find<UQuestlineNode_Entry>(Top.Graph->QuestlineEdGraph), LinkIn(Top.Graph->QuestlineEdGraph, Parent.Graph));

	struct FCase { UQuestlineGraph* Questline; FString Outer; };
	for (const FCase& Case : { FCase{ Parent.Graph, TEXT("QL_StartPinParent") }, FCase{ Top.Graph, TEXT("QL_StartPinTop.Link") } })
	{
		const FString Linked = Case.Outer + TEXT(".Link");
		FPlay Play;
		if (!CompileToPlay(*this, Case.Questline) || !Play.Start(*this, Case.Questline)) return false;
		Play.Finish(Case.Outer + TEXT(".Side"));
		if (!TestTrue(*(Linked + TEXT(", once Side is done: First is Live")), Play.IsLive(Linked + TEXT(".First")))) return false;
		TestFalse(*(Linked + TEXT(", once Side is done: First's prerequisite is met")), Play.IsMet(Case.Questline, Linked + TEXT(".First")));
		TestFalse(*(Linked + TEXT(", once Side is done: Extra is Live")), Play.IsLive(Linked + TEXT(".Extra")));

		Play.Finish(Case.Outer + TEXT(".Gate"));
		TestTrue(*(Linked + TEXT(", once Gate is done: First's prerequisite is met")), Play.IsMet(Case.Questline, Linked + TEXT(".First")));
		TestTrue(*(Linked + TEXT(", once Gate is done: Extra is Live")), Play.IsLive(Linked + TEXT(".Extra")));

		Play.Finish(Linked + TEXT(".First"));
		TestTrue(*(Linked + TEXT(", once First is done: Opening is Live")), Play.IsLive(Linked + TEXT(".Chapter.Opening")));
		TestTrue(*(Linked + TEXT(", once First is done: Closing's prerequisite is met")), Play.IsMet(Case.Questline, Linked + TEXT(".Chapter.Closing")));
	}
	return true;
}

/**
 * Refresh from Sources returns what it changed, which is what the editor's toast is written from. Called this way it shows no toast: that
 * is left to the menu entry and the details button, so a test can refresh a Start node without one.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartNode_RefreshResult,
	"SimpleQuest.StartNode.RefreshFromSourcesReturnsWhatItChanged", QuestStartNodeTest::Flags)
bool FQuestStartNode_RefreshResult::RunTest(const FString& Parameters)
{
	using namespace QuestStartNodeTest;
	const int32 ToastsAtFirst = ToastsOnScreen();

	FStartFixture F(TEXT("/Temp/QuestStartRefreshResult"));
	const auto Refresh = [&F]()
	{
		const FStartNodeRefreshResult Did = F.Start->ImportOutcomePinsFromParent();
		return FString::Printf(TEXT("%d imported, %d marked stale, %d relabeled"), Did.Imported, Did.MarkedStale, Did.Relabeled);
	};

	TestEqual(TEXT("a refresh with nothing wired in"), Refresh(), FString(TEXT("0 imported, 0 marked stale, 0 relabeled")));

	Wire(F.First, F.Chapter);
	Wire(F.Second, F.Chapter);
	TestEqual(TEXT("a refresh with two Steps wired in"), Refresh(), FString(TEXT("2 imported, 0 marked stale, 0 relabeled")));
	TestEqual(TEXT("a second refresh with nothing changed"), Refresh(), FString(TEXT("0 imported, 0 marked stale, 0 relabeled")));

	F.SetExposed(0, false);
	TestEqual(TEXT("a refresh after one pin was hidden in the details"), Refresh(), FString(TEXT("1 imported, 0 marked stale, 0 relabeled")));

	F.First->NodeLabel = FText::FromString(TEXT("Prologue"));
	TestEqual(TEXT("a refresh after one source was renamed"), Refresh(), FString(TEXT("0 imported, 0 marked stale, 1 relabeled")));

	Unwire(F.Second, F.Chapter);
	TestEqual(TEXT("a refresh after one source was unwired"), Refresh(), FString(TEXT("0 imported, 1 marked stale, 0 relabeled")));

	Wire(F.Second, F.Chapter);
	Unwire(F.First, F.Chapter);
	TestEqual(TEXT("a refresh after one source was wired back in and the other unwired"), Refresh(),
		FString(TEXT("1 imported, 1 marked stale, 0 relabeled")));

	TestEqual(TEXT("toasts those refreshes put on screen"), ToastsOnScreen() - ToastsAtFirst, 0);
	return true;
}

/** A prerequisite on a Start pin that's out of date can't be met or missed, so the compiler warns that it's ignored. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartNode_StalePinPrerequisite, "SimpleQuest.StartNode.StalePinPrerequisiteWarns", QuestStartNodeTest::Flags)
bool FQuestStartNode_StalePinPrerequisite::RunTest(const FString& Parameters)
{
	using namespace QuestStartNodeTest;
	const FString Ignored = TEXT("The prerequisite wired to the Start node's pin 'Any (First)' is ignored");
	AddExpectedMessagePlain(Ignored, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	FStartFixture F(TEXT("/Temp/QuestStartStalePrerequisite"));
	Wire(F.First, F.Chapter);
	F.Start->ImportOutcomePinsFromParent();
	Wire(F.Start, F.Opening);
	F.Pin(TEXT("Any (First)"))->MakeLinkTo(PrereqIn(F.Opening));
	Unwire(F.First, F.Chapter);
	F.Start->ImportOutcomePinsFromParent();
	if (!TestTrue(TEXT("the pin is stale once First isn't wired in"), F.Pin(TEXT("Any (First)")) && F.Pin(TEXT("Any (First)"))->bOrphanedPin)) return false;

	const TUniquePtr<FQuestlineGraphCompiler> Compiler = ISimpleQuestEditorModule::Get().CreateCompiler();
	TestTrue(TEXT("the questline compiles"), Compiler->Compile(F.Graph));
	TestEqual(TEXT("warnings"), Compiler->GetNumWarnings(), 1);
	return true;
}

#endif


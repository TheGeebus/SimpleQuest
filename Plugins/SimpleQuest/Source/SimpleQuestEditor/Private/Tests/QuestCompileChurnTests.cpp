// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "ISimpleQuestEditorModule.h"
#include "Misc/AutomationTest.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupEntry.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupExit.h"
#include "Nodes/Groups/QuestlineNode_PrerequisiteRuleEntry.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Nodes/Utility/QuestlineNode_ClearBlocked.h"
#include "Nodes/Utility/QuestlineNode_DeactivateQuest.h"
#include "Nodes/Utility/QuestlineNode_SetBlocked.h"
#include "Objectives/Examples/GoToQuestObjective.h"
#include "Quests/ClearBlockedNode.h"
#include "Quests/DeactivateQuestNode.h"
#include "Quests/QuestlineGraph.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/SetBlockedNode.h"
#include "Serialization/ArchiveObjectCrc32.h"
#include "Tests/QuestGraphFixture.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "Utilities/QuestlineGraphCompiler.h"
#include "Utilities/ScopedFixtureGameplayTags.h"

namespace QuestCompileChurn_Internal
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	// The fixture moved to Tests/QuestGraphFixture.h once the export tests needed the same graph. Pulled in unqualified
	// so every call site below reads exactly as it did when the struct lived here.
	using QuestTestFixtures::FCompileFixture;
	using QuestTestFixtures::FixtureDisplayName;
	using QuestTestFixtures::FixtureDescription;

	/**
	 * Registry key, subobject name, and a checksum of serialized properties - keys prove the same nodes were produced,
	 * names catch the renaming that churns a package's export table, the CRC catches everything else drifting.
	 */
	struct FCompiledFingerprint
	{
		TArray<FName> Keys;
		TArray<FName> ObjectNames;
		TArray<uint32> PropertyCrcs;
	};

	FCompiledFingerprint Fingerprint(const UQuestlineGraph* Graph)
	{
		FCompiledFingerprint Out;
		for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : Graph->GetCompiledNodes())
		{
			Out.Keys.Add(Pair.Key);
			Out.ObjectNames.Add(Pair.Value ? Pair.Value->GetFName() : NAME_None);

			FArchiveObjectCrc32 Crc;
			Out.PropertyCrcs.Add(Pair.Value ? Crc.Crc32(Pair.Value) : 0);
		}
		return Out;
	}

	bool Compile(UQuestlineGraph* Graph)
	{
		TUniquePtr<FQuestlineGraphCompiler> Compiler = ISimpleQuestEditorModule::Get().CreateCompiler();
		return Compiler->Compile(Graph);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompile_RecompileIsStable, "SimpleQuest.Compile.RecompileIsStable", QuestCompileChurn_Internal::TestFlags)
bool FQuestCompile_RecompileIsStable::RunTest(const FString& Parameters)
{
	using namespace QuestCompileChurn_Internal;

	// Compiling a graph nobody edited must produce the same compiled objects, under the same names, with the same contents.
	// Anything else rewrites the .uasset on every compile, so a code-only change that happens to open the editor lands a
	// binary diff, and an adopter's first compile dirties content they never touched.
	FCompileFixture Fixture(TEXT("/Temp/QuestCompileStable"));
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	TestTrue(TEXT("First compile succeeds"), Compile(Fixture.Graph));
	const FCompiledFingerprint Before = Fingerprint(Fixture.Graph);
	TestTrue(TEXT("First compile produced nodes"), Before.Keys.Num() > 0);

	TestTrue(TEXT("Second compile succeeds"), Compile(Fixture.Graph));
	const FCompiledFingerprint After = Fingerprint(Fixture.Graph);

	TestEqual(TEXT("Same compiled nodes"), After.Keys, Before.Keys);
	TestEqual(TEXT("Same subobject names - a rename churns the package with no graph change"), After.ObjectNames, Before.ObjectNames);
	TestEqual(TEXT("Same compiled contents"), After.PropertyCrcs, Before.PropertyCrcs);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompile_RecompileDoesNotDirty, "SimpleQuest.Compile.RecompileDoesNotDirty", QuestCompileChurn_Internal::TestFlags)
bool FQuestCompile_RecompileDoesNotDirty::RunTest(const FString& Parameters)
{
	using namespace QuestCompileChurn_Internal;

	// Byte-stable output is not enough on its own: an unconditional Modify() marks the package dirty before the compile can
	// know whether anything will change, so the editor prompts to save untouched assets and they get committed out of habit.
	FCompileFixture Fixture(TEXT("/Temp/QuestCompileDirty"));
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	TestTrue(TEXT("First compile succeeds"), Compile(Fixture.Graph));
	Fixture.Package->SetDirtyFlag(false);

	TestTrue(TEXT("Second compile succeeds"), Compile(Fixture.Graph));
	TestFalse(TEXT("Recompiling an unchanged graph dirties the package"), Fixture.Package->IsDirty());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompile_RealChangeStillDirties, "SimpleQuest.Compile.RealChangeStillDirties", QuestCompileChurn_Internal::TestFlags)
bool FQuestCompile_RealChangeStillDirties::RunTest(const FString& Parameters)
{
	using namespace QuestCompileChurn_Internal;

	// The seatbelt for the test above. Suppressing a spurious dirty flag is a small win; suppressing a real one loses the
	// user's work at editor close. This must stay green through any change that makes RecompileDoesNotDirty pass - an
	// in-place compiler that silently skips a write it should have made fails HERE and nowhere else.
	FCompileFixture Fixture(TEXT("/Temp/QuestCompileChange"));
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	TestTrue(TEXT("First compile succeeds"), Compile(Fixture.Graph));
	Fixture.Package->SetDirtyFlag(false);

	// Change the questline's identity: it is the tag namespace every compiled node is keyed under, so every key changes and
	// no fingerprint or diff can honestly call this unchanged.
	Fixture.Graph->SetQuestlineID(TEXT("QL_CompileFixture_Renamed"));

	TestTrue(TEXT("Second compile succeeds"), Compile(Fixture.Graph));
	TestTrue(TEXT("A graph that actually changed still dirties its package"), Fixture.Package->IsDirty());

	return true;
}

/**
 * One compile of a new questline is enough: compiling again changes nothing. That goes for each kind of prerequisite, for a Quest's inner
 * graph, for a linked questline, and for a questline with a renamed node. All of them refer to tags that didn't exist before the compile.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompile_OneCompileIsEnough, "SimpleQuest.Compile.OneCompileIsEnough", QuestCompileChurn_Internal::TestFlags)
bool FQuestCompile_OneCompileIsEnough::RunTest(const FString& Parameters)
{
	using namespace QuestCompileChurn_Internal;
	using namespace QuestTestFixtures;

	FGameplayTag Rule;
	const FGameplayTag Reached = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Reached"));
	const FScopedFixtureGameplayTags RuleTag(TEXT("SimpleQuest"), TEXT("SimpleQuest"), { { Rule, TEXT("SimpleQuest.PrereqRule.CompileOnceFixture") } });

	const auto AddUnlabeled = [](UEdGraph* Graph, UQuestlineNodeBase* Node)
	{
		Node->CreateNewGuid();
		Node->AllocateDefaultPins();
		Graph->AddNode(Node, false, false);
		return Node;
	};
	const auto Pin = [](const UQuestlineNodeBase* Node, const EQuestPinRole Role) { return Node->GetPinByRole(Role); };

	// First starts Chapter and ends with Reached. The nodes inside Chapter wait for Chapter's own Start pins.
	const auto Build = [&](FCompileFixture& Fixture)
	{
		UEdGraph* Root = Fixture.Graph->QuestlineEdGraph;
		UQuestlineNode_Step* First = Find<UQuestlineNode_Step>(Root, TEXT("First"));
		UQuestlineNode_Step* Second = Find<UQuestlineNode_Step>(Root, TEXT("Second"));
		First->QuestGuid = FGuid::NewGuid();
		Second->QuestGuid = FGuid::NewGuid();
		First->ObjectiveClass = UGoToQuestObjective::StaticClass();
		First->RefreshOutcomePins();
		Wire(Find<UQuestlineNode_Entry>(Root), First);
		Wire(Find<UQuestlineNode_Entry>(Root), Second);
		Pin(First, EQuestPinRole::NamedOutcomeOut)->MakeLinkTo(Pin(Second, EQuestPinRole::PrereqIn));

		UQuestlineNode_Quest* Chapter = Place<UQuestlineNode_Quest>(Root, TEXT("Chapter"));
		Wire(First, Chapter);
		Pin(Second, EQuestPinRole::AnyOutcomeOut)->MakeLinkTo(Pin(Chapter, EQuestPinRole::PrereqIn));
		UQuestlineNode_Step* Opening = Place<UQuestlineNode_Step>(Chapter->GetInnerGraph(), TEXT("Opening"));
		UQuestlineNode_Step* Closing = Place<UQuestlineNode_Step>(Chapter->GetInnerGraph(), TEXT("Closing"));
		StartFromEachSource(Chapter, Opening);
		UQuestlineNode_Entry* ChapterStart = Find<UQuestlineNode_Entry>(Chapter->GetInnerGraph());
		Pin(ChapterStart, EQuestPinRole::AnyOutcomeOut)->MakeLinkTo(Pin(Opening, EQuestPinRole::PrereqIn));
		Pin(ChapterStart, EQuestPinRole::NamedOutcomeOut)->MakeLinkTo(Pin(Closing, EQuestPinRole::PrereqIn));

		UQuestlineNode_Exit* Exit = NewObject<UQuestlineNode_Exit>(Root, NAME_None, RF_Transactional);
		Exit->OutcomeTag = Reached;
		Wire(Second, AddUnlabeled(Root, Exit));
		return First;
	};

	FCompileFixture Linked(TEXT("/Temp/QuestCompileOnceLinked"));
	Linked.Graph->Rename(TEXT("QL_CompileOnceLinked"));
	Build(Linked);
	FCompileFixture Fixture(TEXT("/Temp/QuestCompileOnce"));
	Fixture.Graph->Rename(TEXT("QL_CompileOnce"));
	UQuestlineNode_Step* First = Build(Fixture);
	UEdGraph* Root = Fixture.Graph->QuestlineEdGraph;
	UQuestlineNode_PrerequisiteRuleEntry* RuleEntry = NewObject<UQuestlineNode_PrerequisiteRuleEntry>(Root, NAME_None, RF_Transactional);
	RuleEntry->GroupTag = Rule;
	Pin(First, EQuestPinRole::NamedOutcomeOut)->MakeLinkTo(Pin(AddUnlabeled(Root, RuleEntry), EQuestPinRole::PrereqIn));
	UQuestlineNode_LinkedQuestline* Link = Place<UQuestlineNode_LinkedQuestline>(Root, TEXT("Link"));
	Link->LinkedGraph = Linked.Graph;
	Wire(First, Link);

	for (const TCHAR* Case : { TEXT("a new questline"), TEXT("a renamed node") })
	{
		if (!TestTrue(*FString::Printf(TEXT("%s: the first compile succeeds"), Case), Compile(Fixture.Graph))) return false;
		const FCompiledFingerprint Once = Fingerprint(Fixture.Graph);
		const TObjectPtr<UQuestNodeBase>* Last = Fixture.Graph->GetCompiledNodes().Find(TEXT("SimpleQuest.Questline.QL_CompileOnce.Second"));
		TestTrue(*FString::Printf(TEXT("%s: the questline completes when Second does"), Case), Last && (*Last)->GetResolvedGraphsOnAnyOutcome().Num() == 1);
		TestTrue(*FString::Printf(TEXT("%s: the second compile succeeds"), Case), Compile(Fixture.Graph));
		const FCompiledFingerprint Twice = Fingerprint(Fixture.Graph);
		if (!TestEqual(*FString::Printf(TEXT("%s: the nodes of the second compile"), Case), Twice.Keys, Once.Keys)) return false;
		for (int32 i = 0; i < Once.Keys.Num(); ++i)
		{
			TestEqual(*FString::Printf(TEXT("%s: the contents of '%s' after the second compile"), Case, *Once.Keys[i].ToString()), Twice.PropertyCrcs[i], Once.PropertyCrcs[i]);
		}
		First->NodeLabel = FText::FromString(TEXT("Renamed"));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompile_CompiledNodeCarriesDisplayPayload, "SimpleQuest.Compile.CompiledNodeCarriesDisplayPayload", QuestCompileChurn_Internal::TestFlags)
bool FQuestCompile_CompiledNodeCarriesDisplayPayload::RunTest(const FString& Parameters)
{
	using namespace QuestCompileChurn_Internal;

	// The three churn tests above assert that compiling twice produces the SAME thing. None of them assert that it
	// produces the RIGHT thing - and a compiled node that quietly stops carrying its authored display fields is stable
	// in exactly the way they check for. That is not hypothetical: a bad edit anchor deleted the branch copying
	// DisplayName / Description / DisplayData onto non-linked nodes, every test here stayed green, and it surfaced only
	// when a quest showed default description text in the running game.
	FCompileFixture Fixture(TEXT("/Temp/QuestCompileDisplay"));
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	if (!TestTrue(TEXT("Compile succeeds"), Compile(Fixture.Graph))) return false;

	int32 Checked = 0;
	for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : Fixture.Graph->GetCompiledNodes())
	{
		const UQuestNodeBase* Node = Pair.Value;
		if (!Node) continue;

		TestEqual(*FString::Printf(TEXT("'%s' carries its authored DisplayName"), *Pair.Key.ToString()),
			Node->GetDisplayName().ToString(), FixtureDisplayName);
		TestEqual(*FString::Printf(TEXT("'%s' carries its authored Description"), *Pair.Key.ToString()),
			Node->GetDescription().ToString(), FixtureDescription);
		TestEqual(*FString::Printf(TEXT("'%s' carries its authored DisplayData"), *Pair.Key.ToString()),
			Node->GetDisplayData(), Fixture.DisplayData);
		++Checked;
	}

	// Without this the loop above passes vacuously on an empty map, which is the failure mode the whole test exists for.
	TestTrue(TEXT("At least one compiled node was checked"), Checked > 0);

	return true;
}

/** The checkboxes on Set Blocked, Clear Blocked, and Deactivate Quest reach the nodes that run, whichever way they are set. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompile_BlockNodesKeepInnerGraphs, "SimpleQuest.Compile.BlockNodesKeepInnerGraphs", QuestCompileChurn_Internal::TestFlags)
bool FQuestCompile_BlockNodesKeepInnerGraphs::RunTest(const FString& Parameters)
{
	using namespace QuestCompileChurn_Internal;

	FCompileFixture Fixture(TEXT("/Temp/QuestCompileBlockNodes"));
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	UEdGraph* EdGraph = Fixture.Graph->QuestlineEdGraph;
	UQuestlineNode_SetBlocked* SetBlocked = NewObject<UQuestlineNode_SetBlocked>(EdGraph, NAME_None, RF_Transactional);
	UQuestlineNode_ClearBlocked* ClearBlocked = NewObject<UQuestlineNode_ClearBlocked>(EdGraph, NAME_None, RF_Transactional);
	UQuestlineNode_DeactivateQuest* DeactivateQuest = NewObject<UQuestlineNode_DeactivateQuest>(EdGraph, NAME_None, RF_Transactional);
	TestFalse(TEXT("Deactivate Inner Graphs is on for a Deactivate Quest node as placed"), DeactivateQuest->bDeactivateInnerGraphs);
	for (UEdGraphNode* Node : TArray<UEdGraphNode*>{ SetBlocked, ClearBlocked, DeactivateQuest })
	{
		Node->CreateNewGuid();
		Node->AllocateDefaultPins();
		EdGraph->AddNode(Node, false, false);
	}

	// The runtime nodes keep their settings to themselves, so read them the way the engine saves them.
	const auto Compiled = [this, &Fixture](const UClass* NodeClass, const TCHAR* Setting) -> TOptional<bool>
	{
		const FBoolProperty* Property = FindFProperty<FBoolProperty>(NodeClass, Setting);
		if (!TestNotNull(*FString::Printf(TEXT("%s has %s"), *NodeClass->GetName(), Setting), Property)) return {};
		for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : Fixture.Graph->GetCompiledNodes())
		{
			if (Pair.Value && Pair.Value->IsA(NodeClass)) return Property->GetPropertyValue_InContainer(Pair.Value);
		}
		return {};
	};
	for (const bool bInnerGraphs : { true, false })
	{
		if (!bInnerGraphs)
		{
			SetBlocked->bBlockInnerGraphs = false;
			ClearBlocked->bUnblockInnerGraphs = false;
		}
		DeactivateQuest->bDeactivateInnerGraphs = bInnerGraphs;   // off as placed, so it is switched on first
		if (!TestTrue(TEXT("Compile succeeds"), Compile(Fixture.Graph))) return false;
		const TCHAR* Which = bInnerGraphs ? TEXT("as placed") : TEXT("switched off");
		TestTrue(*FString::Printf(TEXT("Block Inner Graphs, %s, is the same on the compiled node"), Which),
			Compiled(USetBlockedNode::StaticClass(), TEXT("bBlockInnerGraphs")) == bInnerGraphs);
		TestTrue(*FString::Printf(TEXT("Unblock Inner Graphs, %s, is the same on the compiled node"), Which),
			Compiled(UClearBlockedNode::StaticClass(), TEXT("bUnblockInnerGraphs")) == bInnerGraphs);
		TestTrue(*FString::Printf(TEXT("Deactivate Inner Graphs, switched %s, is the same on the compiled node"), bInnerGraphs ? TEXT("on") : TEXT("off")),
			Compiled(UDeactivateQuestNode::StaticClass(), TEXT("bDeactivateInnerGraphs")) == bInnerGraphs);
	}
	return true;
}

/** Every node that runs has an ID of its own, which is what a save finds it by. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompile_EveryNodeHasASaveId, "SimpleQuest.Compile.EveryNodeHasASaveId", QuestCompileChurn_Internal::TestFlags)
bool FQuestCompile_EveryNodeHasASaveId::RunTest(const FString& Parameters)
{
	using namespace QuestCompileChurn_Internal;

	FGameplayTag Group, Rule;
	const FScopedFixtureGameplayTags FixtureTags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), {
		{ Group, TEXT("SimpleQuest.ActivationGroup.CompileFixture") },
		{ Rule,  TEXT("SimpleQuest.PrereqRule.CompileFixture") },
	});
	FCompileFixture Fixture(TEXT("/Temp/QuestCompileSaveIds"));
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	UEdGraph* EdGraph = Fixture.Graph->QuestlineEdGraph;
	const auto Add = [EdGraph](auto* Node)
	{
		Node->CreateNewGuid();
		Node->AllocateDefaultPins();
		EdGraph->AddNode(Node, false, false);
		return Node;
	};
	Add(NewObject<UQuestlineNode_SetBlocked>(EdGraph, NAME_None, RF_Transactional));
	Add(NewObject<UQuestlineNode_ActivationGroupEntry>(EdGraph, NAME_None, RF_Transactional))->GroupTag = Group;
	Add(NewObject<UQuestlineNode_ActivationGroupExit>(EdGraph, NAME_None, RF_Transactional))->GroupTag = Group;
	Add(NewObject<UQuestlineNode_PrerequisiteRuleEntry>(EdGraph, NAME_None, RF_Transactional))->GroupTag = Rule;
	for (UEdGraphNode* Node : EdGraph->Nodes)   // placing a node in the editor does this
	{
		if (UQuestlineNodeBase* Placed = Cast<UQuestlineNodeBase>(Node)) { Placed->QuestGuid = FGuid::NewGuid(); }
	}
	if (!TestTrue(TEXT("Compile succeeds"), Compile(Fixture.Graph))) return false;

	TSet<FGuid> Ids;
	for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : Fixture.Graph->GetCompiledNodes())
	{
		if (!TestNotNull(*Pair.Key.ToString(), Pair.Value.Get())) continue;
		bool bTaken = false;
		Ids.Add(Pair.Value->GetQuestGuid(), &bTaken);
		TestTrue(*FString::Printf(TEXT("%s has an ID of its own"), *Pair.Value->GetClass()->GetName()), Pair.Value->GetQuestGuid().IsValid() && !bTaken);
	}
	TestEqual(TEXT("Compiled nodes: two Steps, Set Blocked, both halves of the group, and the rule"), Fixture.Graph->GetCompiledNodes().Num(), 6);
	return true;
}

/**
 * One completion ends the questline once. The compiler refuses a Step that reaches the same end node by two routes a single completion
 * fires, whether a route runs straight to the end node or through utility nodes. It used to see only the straight ones.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompile_ACompletionEndsTheQuestlineOnce,
	"SimpleQuest.Compile.ACompletionThatWouldEndTheQuestlineTwiceIsRefused", QuestCompileChurn_Internal::TestFlags)
bool FQuestCompile_ACompletionEndsTheQuestlineOnce::RunTest(const FString& Parameters)
{
	using namespace QuestCompileChurn_Internal;
	using namespace QuestTestFixtures;

	const FGameplayTag Reached = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Reached"));
	const auto Pin = [](const UQuestlineNodeBase* Node, const EQuestPinRole Role) { return Node->GetPinByRole(Role); };

	// First has a named outcome pin and an Any Outcome pin. Second is a Step of its own. End is the questline's one end node.
	struct FPieces
	{
		UEdGraphPin* Named = nullptr;
		UEdGraphPin* Any = nullptr;
		UEdGraphPin* End = nullptr;
		UEdGraphPin* SecondIn = nullptr;
		UEdGraph* Root = nullptr;

		/** A utility node that passes on what reaches it. Returns its input; OutForward is its output. */
		UEdGraphPin* PassThrough(UEdGraphPin*& OutForward) const
		{
			UQuestlineNode_SetBlocked* Node = NewObject<UQuestlineNode_SetBlocked>(Root, NAME_None, RF_Transactional);
			Node->CreateNewGuid();
			Node->QuestGuid = FGuid::NewGuid();
			Node->AllocateDefaultPins();
			Root->AddNode(Node, false, false);
			OutForward = Node->GetPinByRole(EQuestPinRole::ExecForwardOut);
			return Node->GetPinByRole(EQuestPinRole::ExecIn);
		}
	};

	int32 CaseNumber = 0;
	const auto Case = [&](const TCHAR* Label, const bool bCompiles, TFunctionRef<void(const FPieces&)> WireIt)
	{
		FCompileFixture Fixture(*FString::Printf(TEXT("/Temp/QuestCompileEndsOnce%d"), ++CaseNumber));
		if (!TestTrue(*FString::Printf(TEXT("%s: the fixture built"), Label), Fixture.IsValid())) return;

		FPieces P;
		P.Root = Fixture.Graph->QuestlineEdGraph;
		UQuestlineNode_Step* First = Find<UQuestlineNode_Step>(P.Root, TEXT("First"));
		UQuestlineNode_Step* Second = Find<UQuestlineNode_Step>(P.Root, TEXT("Second"));
		First->QuestGuid = FGuid::NewGuid();
		Second->QuestGuid = FGuid::NewGuid();
		First->ObjectiveClass = UGoToQuestObjective::StaticClass();
		First->RefreshOutcomePins();
		Wire(Find<UQuestlineNode_Entry>(P.Root), First);

		UQuestlineNode_Exit* Exit = NewObject<UQuestlineNode_Exit>(P.Root, NAME_None, RF_Transactional);
		Exit->OutcomeTag = Reached;
		Exit->CreateNewGuid();
		Exit->AllocateDefaultPins();
		P.Root->AddNode(Exit, false, false);

		P.Named = Pin(First, EQuestPinRole::NamedOutcomeOut);
		P.Any = Pin(First, EQuestPinRole::AnyOutcomeOut);
		P.End = Exit->FindPin(TEXT("Outcome"), EGPD_Input);
		P.SecondIn = Pin(Second, EQuestPinRole::ExecIn);
		if (!TestTrue(*FString::Printf(TEXT("%s: the Step has both pins and the end node has its input"), Label), P.Named && P.Any && P.End && P.SecondIn)) return;
		WireIt(P);

		TestEqual(*FString::Printf(TEXT("%s: compiles"), Label), Compile(Fixture.Graph), bCompiles);
	};

	// Each refused case logs the error once. The text is the part of the message that says what is wrong.
	AddExpectedMessagePlain(TEXT("more than once for one completion"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 6);

	Case(TEXT("A named pin and Any Outcome, both wired straight to the end node"), false, [](const FPieces& P)
	{
		P.Named->MakeLinkTo(P.End);
		P.Any->MakeLinkTo(P.End);
	});
	Case(TEXT("A named pin through a utility node, and Any Outcome straight to the end node"), false, [](const FPieces& P)
	{
		UEdGraphPin* Out = nullptr;
		P.Named->MakeLinkTo(P.PassThrough(Out));
		Out->MakeLinkTo(P.End);
		P.Any->MakeLinkTo(P.End);
	});
	Case(TEXT("Any Outcome through a utility node, and a named pin straight to the end node"), false, [](const FPieces& P)
	{
		UEdGraphPin* Out = nullptr;
		P.Any->MakeLinkTo(P.PassThrough(Out));
		Out->MakeLinkTo(P.End);
		P.Named->MakeLinkTo(P.End);
	});
	Case(TEXT("A named pin through two utility nodes in a row, and Any Outcome straight to the end node"), false, [](const FPieces& P)
	{
		UEdGraphPin* FirstOut = nullptr;
		UEdGraphPin* SecondOut = nullptr;
		P.Named->MakeLinkTo(P.PassThrough(FirstOut));
		FirstOut->MakeLinkTo(P.PassThrough(SecondOut));
		SecondOut->MakeLinkTo(P.End);
		P.Any->MakeLinkTo(P.End);
	});
	Case(TEXT("One pin wired to the end node both straight and through a utility node"), false, [](const FPieces& P)
	{
		UEdGraphPin* Out = nullptr;
		P.Any->MakeLinkTo(P.PassThrough(Out));
		Out->MakeLinkTo(P.End);
		P.Any->MakeLinkTo(P.End);
	});
	Case(TEXT("A named pin into a loop of two utility nodes that also reaches the end node, and Any Outcome straight to it"), false, [](const FPieces& P)
	{
		UEdGraphPin* FirstOut = nullptr;
		UEdGraphPin* SecondOut = nullptr;
		UEdGraphPin* FirstIn = P.PassThrough(FirstOut);
		P.Named->MakeLinkTo(FirstIn);
		FirstOut->MakeLinkTo(P.PassThrough(SecondOut));
		SecondOut->MakeLinkTo(FirstIn);
		SecondOut->MakeLinkTo(P.End);
		P.Any->MakeLinkTo(P.End);
	});

	// What has to go on compiling.
	Case(TEXT("A named pin through a utility node to the end node, and nothing else"), true, [](const FPieces& P)
	{
		UEdGraphPin* Out = nullptr;
		P.Named->MakeLinkTo(P.PassThrough(Out));
		Out->MakeLinkTo(P.End);
	});
	Case(TEXT("Any Outcome to the end node, and a named pin through a utility node to another Step"), true, [](const FPieces& P)
	{
		UEdGraphPin* Out = nullptr;
		P.Named->MakeLinkTo(P.PassThrough(Out));
		Out->MakeLinkTo(P.SecondIn);
		P.Any->MakeLinkTo(P.End);
	});
	Case(TEXT("A named pin to a Step that itself ends the questline, and Any Outcome straight to the end node"), true, [](const FPieces& P)
	{
		P.Named->MakeLinkTo(P.SecondIn);
		Cast<UQuestlineNodeBase>(P.SecondIn->GetOwningNode())->GetPinByRole(EQuestPinRole::AnyOutcomeOut)->MakeLinkTo(P.End);
		P.Any->MakeLinkTo(P.End);
	});
	return true;
}

/** The compiler refuses a Step whose objective class was deleted or renamed, and one whose class is abstract. Each used to compile. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompile_AStepNeedsAnObjectiveClassThatCanBeMade,
	"SimpleQuest.Compile.AStepWhoseObjectiveClassIsGoneOrAbstractIsRefused", QuestCompileChurn_Internal::TestFlags)
bool FQuestCompile_AStepNeedsAnObjectiveClassThatCanBeMade::RunTest(const FString& Parameters)
{
	using namespace QuestCompileChurn_Internal;
	using namespace QuestTestFixtures;

	{
		FCompileFixture Fixture(TEXT("/Temp/QuestCompileObjectiveGone"));
		if (!TestTrue(TEXT("The fixture built"), Fixture.IsValid())) return false;
		if (!TestTrue(TEXT("The fixture compiles as built"), Compile(Fixture.Graph))) return false;

		Find<UQuestlineNode_Step>(Fixture.Graph->QuestlineEdGraph, TEXT("First"))->ObjectiveClass =
			TSoftClassPtr<UQuestObjective>(FSoftObjectPath(TEXT("/Script/SimpleQuest.AnObjectiveClassThatWasDeleted")));
		AddExpectedMessagePlain(TEXT("its Objective Class '/Script/SimpleQuest.AnObjectiveClassThatWasDeleted' could not be loaded"),
			ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);

		// The engine's own warning for a class it cannot find. It gives it once for a path, so whether it comes depends on what ran before.
		AddExpectedMessagePlain(TEXT("Failed to find object"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		TestFalse(TEXT("A Step whose objective class is gone compiles"), Compile(Fixture.Graph));
	}
	{
		FCompileFixture Fixture(TEXT("/Temp/QuestCompileObjectiveAbstract"));
		if (!TestTrue(TEXT("The fixture built"), Fixture.IsValid())) return false;

		// The runtime module's test class, found by its path because its header is private to that module.
		UClass* Abstract = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuestStepGateTestAbstractObjective"));
		if (!TestNotNull(TEXT("The abstract objective class exists"), Abstract)) return false;
		Find<UQuestlineNode_Step>(Fixture.Graph->QuestlineEdGraph, TEXT("First"))->ObjectiveClass = Abstract;
		AddExpectedMessagePlain(TEXT("its Objective Class 'QuestStepGateTestAbstractObjective' is abstract"),
			ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
		TestFalse(TEXT("A Step whose objective class is abstract compiles"), Compile(Fixture.Graph));
	}
	return true;
}

#endif


// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestPlacementFixture.h"
#include "Algo/Reverse.h"
#include "Tests/QuestManagerExtensionProbe.h"
#include "Settings/SimpleQuestSettings.h"
#include "Tests/QuestOperationLifetimeTestSupport.h"
#include "ISimpleQuestEditorModule.h"
#include "Events/QuestEndedEvent.h"
#include "Misc/ScopeExit.h"
#include "Nodes/QuestlineNode_Knot.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteFactTag.h"
#include "Nodes/Utility/QuestlineNode_PrereqGate.h"
#include "Nodes/Utility/QuestlineNode_AddFact.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Utilities/QuestTagComposer.h"

namespace QuestRuntimeContracts
{
using namespace QuestCompilePublicationTests;
using API = USimpleQuestBlueprintLibrary;

struct FExitRoute
{
	QuestTestFixtures::FCompileFixture Asset{*(TEXT("/Temp/") + UniqueName())};
	UQuestlineNode_AddFact* Effect = nullptr;
	const FGameplayTag Fact = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));

	bool Build(bool ThroughKnot)
	{
		Asset.Graph->SetQuestlineID(UniqueName());
		auto* Graph = Asset.Graph->QuestlineEdGraph.Get();
		auto* Entry = Cast<UQuestlineNode_Entry>(EntryOf(*Graph));
		TArray<UQuestlineNode_Step*> Steps;
		Graph->GetNodesOfClass(Steps);
		if (!Entry || Steps.Num() != 2 || !StartFirst(*Asset.Graph)) return false;
		Entry->bShowDeactivationPins = true;
		if (!Entry->FindPin(TEXT("Deactivated"), EGPD_Output))
			Entry->CreatePin(EGPD_Output, TEXT("QuestDeactivated"), TEXT("Deactivated"));
		Effect = AddNode<UQuestlineNode_AddFact>(*Graph);
		Effect->Facts.AddTag(Fact);
		AssignMissingPlacementIds(*Asset.Graph);
		if (!Wire(Entry, TEXT("Deactivated"), Steps[1], TEXT("Activate"))) return false;
		if (!ThroughKnot) return Wire(Entry, TEXT("Deactivated"), Effect, TEXT("Enter"));
		auto* Knot = AddNode<UQuestlineNode_Knot>(*Graph);
		return Wire(Entry, TEXT("Deactivated"), Knot, TEXT("KnotIn")) && Wire(Knot, TEXT("KnotOut"), Effect, TEXT("Enter"));
	}
};

// Simulate an extension changing an authored address after compiling the nodes.
struct FChangedAddress final : FQuestlineGraphCompiler
{
	UEdGraphNode* Target = nullptr;
	TArray<FName> CompileGraph(UEdGraph* Graph, const FString& Prefix, const TArray<FString>& Aliases,
		const TMap<FName, TArray<FQuestBoundaryCompletion>>& Boundaries, TArray<FString>& Visited,
		TMap<FName, FQuestEntryRouteList>* Routes, bool Resettable) override
	{
		auto Result = FQuestlineGraphCompiler::CompileGraph(Graph, Prefix, Aliases, Boundaries, Visited, Routes, Resettable);
		Target->CreateNewGuid();
		return Result;
	}
};

struct FFilterStep final : FQuestlineGraphTraversalPolicy
{
	const UEdGraphNode* Hidden = nullptr;
	mutable int32 Hits = 0;
	bool IsContentNode(const UEdGraphNode* Node) const override
	{
		++Hits;
		if (Hidden && Node == Hidden) return false;
		return FQuestlineGraphTraversalPolicy::IsContentNode(Node);
	}
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRootRouteLifetime, "SimpleQuest.Runtime.Contract.Routes", QuestCompilePublicationTests::Flags)
bool FQuestRootRouteLifetime::RunTest(const FString&)
{
	using namespace QuestRuntimeContracts;
	for (const bool ViaKnot : {false, true})
	{
		FExitRoute Route;
		if (!TestTrue(TEXT("Editor accepted both routes"), Route.Build(ViaKnot))) return false;
		FQuestlineGraphCompiler Compiler;
		if (!TestTrue(TEXT("Compile both routes"), Compiler.Compile(Route.Asset.Graph))) return false;
		TestEqual(TEXT("Both destinations published"), Route.Asset.Graph->GetEntryDeactivatedActivateTags().Num(), 2);
		const FQuestWorld Game;
		auto* World = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		API::StartQuestline(Game.World, Route.Asset.Graph);
		TestEqual(TEXT("No premature effect"), World->GetFactValue(Route.Fact), 0);
		API::DeactivateQuest(Game.World, Route.Asset.Graph->GetIdentityTag());
		TestTrue(TEXT("Ordinary step reached"), Game.IsActive(*Route.Asset.Graph, TEXT("Second")));
		TestEqual(TEXT("Utility executed exactly once"), World->GetFactValue(Route.Fact), 1);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRejectLostRoute, "SimpleQuest.Runtime.Contract.MissingRoute", QuestCompilePublicationTests::Flags)
bool FQuestRejectLostRoute::RunTest(const FString&)
{
	using namespace QuestRuntimeContracts;
	for (bool PreviouslyPublished : {false, true})
	{
		FExitRoute Route;
		if (!Route.Build(false)) return false;
		UQuestlineGraph* Graph = Route.Asset.Graph;
		FQuestlineGraphCompiler Normal;
		if (PreviouslyPublished && !Normal.Compile(Graph)) return false;
		const auto OldRoutes = Graph->GetEntryDeactivatedActivateTags();
		const auto OldNodes = Graph->GetCompiledNodes();
		const auto OldTags = Graph->GetCompiledQuestTags();
		FChangedAddress Broken;
		Broken.Target = Route.Effect;
		AddExpectedError(TEXT("Unresolved route"), EAutomationExpectedErrorFlags::Contains, 1);
		TestFalse(TEXT("Missing terminal rejects the entire publication"), Broken.Compile(Graph));
		TestTrue(TEXT("Last good routes and tags remain"),
			Graph->GetEntryDeactivatedActivateTags() == OldRoutes && Graph->GetCompiledQuestTags() == OldTags);
		TestTrue(TEXT("Last good instances remain"), Graph->GetCompiledNodes().OrderIndependentCompareEqual(OldNodes));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRouteExtension, "SimpleQuest.Runtime.Contract.Traversal", QuestCompilePublicationTests::Flags)
bool FQuestRouteExtension::RunTest(const FString&)
{
	using namespace QuestRuntimeContracts;
	FCountingGraph Layout;
	auto* Graph = Layout.Source.Graph->QuestlineEdGraph.Get();
	TArray<UQuestlineNode_Step*> Steps;
	Graph->GetNodesOfClass(Steps);
	if (Steps.Num() != 2) return false;
	auto* Entry = EntryOf(*Graph);
	const auto* Schema = Graph->GetSchema();
	const auto Allowed = [&] {
		return Schema->CanCreateConnection(Entry->FindPin(TEXT("Entered"), EGPD_Output),
			Steps[0]->FindPin(TEXT("Activate"), EGPD_Input)).Response != CONNECT_RESPONSE_DISALLOW;
	};
	if (!TestTrue(TEXT("Default schema accepts a step"), Allowed())) return false;
	FQuestlineGraphCompiler Existing;
	auto& Module = ISimpleQuestEditorModule::Get();
	{
		Module.RegisterTraversalPolicyFactory(FQuestTraversalFactory::CreateLambda([Step = Steps[0]]() -> TUniquePtr<FQuestlineGraphTraversalPolicy> {
			auto Filter = MakeUnique<FFilterStep>();
			Filter->Hidden = Step;
			return Filter;
		}));
		ON_SCOPE_EXIT { Module.UnregisterTraversalPolicyFactory(); };
		TestFalse(TEXT("Open graph uses the registered policy"), Allowed());
	}
	if (!TestTrue(TEXT("Removing policy restores default"), Allowed()) || !Layout.Build()) return false;
	FExitRoute Routed;
	if (!Routed.Build(true)) return false;
	{
		Module.RegisterTraversalPolicyFactory(FQuestTraversalFactory::CreateLambda([]() -> TUniquePtr<FQuestlineGraphTraversalPolicy> {
			return MakeUnique<FFilterStep>();
		}));
		ON_SCOPE_EXIT { Module.UnregisterTraversalPolicyFactory(); };
		auto& Filter = static_cast<const FFilterStep&>(Module.GetTraversalPolicy());
		TestTrue(TEXT("Existing compiler accepts default semantics"), Existing.Compile(Routed.Asset.Graph));
		TestTrue(TEXT("Existing compiler consults new policy"), Filter.Hits > 0);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestDirectCompletion, "SimpleQuest.Runtime.Contract.Completion", QuestCompilePublicationTests::Flags)
bool FQuestDirectCompletion::RunTest(const FString&)
{
	using namespace QuestRuntimeContracts;
	FCountingGraph Graph;
	if (!Graph.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	TStrongObjectPtr<UQuestlineGraph> KeepAsset(Graph.Source.Graph);
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	for (int32 Mode : {0, 1, 2})
	{
		const FQuestWorld Game;
		auto* First = Graph.Start(Game);
		if (!First) return false;
		TStrongObjectPtr<UQuestEditingStartObserver> Listener(NewObject<UQuestEditingStartObserver>());
		Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Graph.Tag, Listener.Get(),
			&UQuestEditingStartObserver::ObserveEnded, FSignalRoutingDefaults::ExactOnly);
		First->OnQuestObjectiveComplete.AddDynamic(Listener.Get(), &UQuestEditingStartObserver::Completed);
		Listener->FirstStart = [&] {
			if (!Mode) return;
			API::EndQuestlineRun(Game.World, Graph.Source.Graph);
			if (Mode == 2)
			{
				API::ResetQuestState(Game.World);
				Graph.Start(Game);
				if (QuestOperationLifetime::Retained(*this, First) && QuestOperationLifetime::Retained(*this, First->GetOuter()))
					CollectGarbage(RF_NoFlags);
			}
		};
		Listener->OnDirectEnd = [&] {
			if (Mode == 2)
				if (auto* Replacement = Graph.Get(Game)) Replacement->SetCurrentElements(2);
		};
		if (!CompleteInstance(First, Solved)) return false;
		TestEqual(TEXT("The owner ended once"), Listener->EndCount, 1);
		TestEqual(TEXT("Direct listener received the accepted result"), Listener->DirectEnds, 1);
		TestTrue(TEXT("Original completion parameters"), Listener->OutcomeReceived == Solved && Listener->RouteReceived == Solved.GetTagName());
		if (Mode == 2)
		{
			const auto* Now = Graph.Get(Game);
			TestTrue(TEXT("A retired listener cannot edit the replacement"), Now && Now != First && Now->GetCurrentElements() == 0);
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestBlockedConsistency, "SimpleQuest.Runtime.Contract.SnapshotFlags", QuestCompilePublicationTests::Flags)
bool FQuestBlockedConsistency::RunTest(const FString&)
{
	using namespace QuestRuntimeContracts;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	auto& Setting = GetMutableDefault<USimpleQuestSettings>()->QuestManagerClass;
	const TGuardValue<TSoftClassPtr<UQuestManagerSubsystem>> ManagerClass(Setting, UQuestManagerExtensionProbe::StaticClass());
	const FQuestWorld Writer;
	auto* Objective = Graph.Start(Writer);
	if (!Objective) return false;
	Objective->SetCurrentElements(2);
	API::SetQuestBlocked(Writer.World, Graph.Tag);
	const auto Block = FQuestTagComposer::ResolveStateFactTag(Graph.Tag, EQuestStateLeaf::Blocked);
	FSimpleQuestSaveSnapshot Good;
	if (API::TryCaptureWithoutAdvancing(Writer.World, Good) != EQuestSnapshotCaptureResult::Captured ||
		Good.BlockedPlacements.Num() != 1 || Good.WorldFacts.FindRef(Block) != 1) return false;
	// The same 2/3 must be visible to a C++ extension calling Super outside a save pass.
	const auto* Client = CastChecked<UQuestManagerExtensionProbe>(Writer.Instance->GetSubsystem<UQuestManagerSubsystem>());
	const auto State = Client->CaptureObjectiveStates();
	for (const auto& Pair : Good.ObjectiveStates)
		TestEqual(TEXT("Standalone progress agrees with a full snapshot"), State.FindRef(Pair.Key).CurrentElements, 2);
	TestEqual(TEXT("One active counter despite the block"), State.Num(), 1);
	// Before registration an exact block has no placement row to own it yet.
	{
		const FQuestWorld Cold;
		API::SetQuestBlocked(Cold.World, Graph.Tag, {}, false);
		FSimpleQuestSaveSnapshot Early;
		if (!TestEqual(TEXT("Capture pre-registration block"), API::TryCaptureWithoutAdvancing(Cold.World, Early),
			EQuestSnapshotCaptureResult::Captured)) return false;
		TestTrue(TEXT("No invented owner"), Early.WorldFacts.FindRef(Block) == 1 && Early.BlockedPlacements.IsEmpty());
		const FQuestWorld Fresh;
		if (!RestoreChecked(*this, Fresh.World, Early)) return false;
		TestNull(TEXT("Early block still prevents the first start"), Graph.Start(Fresh));
		API::ClearQuestBlocked(Fresh.World, Graph.Tag);
		TestFalse(TEXT("Adopted block can be released"), Fresh.Instance->GetSubsystem<UWorldStateSubsystem>()->HasFact(Block));
	}
	for (bool LoseFlag : {false, true})
	{
		const FQuestWorld Game;
		auto* Live = Graph.Start(Game);
		if (!Live) return false;
		Live->SetCurrentElements(2);
		auto Broken = Good;
		if (LoseFlag) Broken.BlockedPlacements.Reset();
		else Broken.WorldFacts.Remove(Block);
		TestFalse(TEXT("Inconsistent block rejected before replacement"), API::TryApplyQuestSnapshot(Game.World, Broken, false));
		TestTrue(TEXT("The previous activation is intact"), Graph.Get(Game) == Live && Live->GetCurrentElements() == 2);
		FSimpleQuestSaveSnapshot Output;
		TestEqual(TEXT("Rejected data cannot be overwritten"), API::TryCaptureWithoutAdvancing(Game.World, Output),
			EQuestSnapshotCaptureResult::Unavailable);
		if (!RestoreChecked(*this, Game.World, Good)) return false;
		TestTrue(TEXT("Valid restore retains progress"), Graph.Get(Game) && Graph.Get(Game)->GetCurrentElements() == 2);
		API::ClearQuestBlocked(Game.World, Graph.Tag);
		TestEqual(TEXT("Unblock clears the contribution"), Game.Instance->GetSubsystem<UWorldStateSubsystem>()->GetFactValue(Block), 0);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestWaitingRoot, "SimpleQuest.Runtime.Contract.WaitingRoot", QuestCompilePublicationTests::Flags)
bool FQuestWaitingRoot::RunTest(const FString&)
{
	using namespace QuestRuntimeContracts;
	QuestTestFixtures::FCompileFixture Asset{*(TEXT("/Temp/") + UniqueName())};
	Asset.Graph->SetQuestlineID(UniqueName());
	auto& Graph = *Asset.Graph->QuestlineEdGraph;
	TArray<UQuestlineNode_Step*> Steps;
	Graph.GetNodesOfClass(Steps);
	if (Steps.Num() != 2) return false;
	auto* Gate = AddNode<UQuestlineNode_PrereqGate>(Graph);
	auto* Condition = AddNode<UQuestlineNode_PrerequisiteFactTag>(Graph);
	auto* Exit = AddNode<UQuestlineNode_Exit>(Graph);
	Condition->FactTag = Exit->OutcomeTag = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	if (!Wire(EntryOf(Graph), TEXT("Entered"), Gate, TEXT("Enter")) ||
		!Wire(Condition, TEXT("Exit"), Gate, TEXT("Prerequisites")) ||
		!Wire(Gate, TEXT("Forward"), Steps[0], TEXT("Activate")) ||
		!Wire(Steps[0], TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
	AssignMissingPlacementIds(*Asset.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Asset.Graph)) return false;
	const auto Root = Asset.Graph->GetIdentityTag();
	const auto Step = StepTag(*Asset.Graph, TEXT("First"));
	const auto Live = FQuestTagComposer::ResolveStateFactTag(Root, EQuestStateLeaf::Live);
	for (bool Reload : {false, true})
	{
		const FQuestWorld Game;
		auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		API::StartQuestline(Game.World, Asset.Graph);
		FSimpleQuestSaveSnapshot Saved;
		if (API::TryCaptureWithoutAdvancing(Game.World, Saved) != EQuestSnapshotCaptureResult::Captured ||
			!TestTrue(TEXT("Waiting before the first step"), Saved.WorldFacts.FindRef(Live) == 1 &&
				Saved.DeferredActivations.Num() == 1 && !API::GetActiveObjectiveForTag(Game.World, Step))) return false;
		if (Reload && !RestoreChecked(*this, Game.World, Saved)) return false;
		Facts->AddFact(Condition->FactTag);
		TestEqual(TEXT("The first step reuses the root contribution"), Facts->GetFactValue(Live), 1);
		if (!CompleteInstance(API::GetActiveObjectiveForTag(Game.World, Step), Exit->OutcomeTag)) return false;
		TestTrue(TEXT("A resolved graph is no longer live"), API::IsQuestCompleted(Game.World, Root) &&
			!API::IsQuestLive(Game.World, Root) && !API::GetActiveObjectiveForTag(Game.World, Step));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestMovedRoot, "SimpleQuest.Runtime.Contract.MovedRoot", QuestCompilePublicationTests::Flags)
bool FQuestMovedRoot::RunTest(const FString&)
{
	using namespace QuestRuntimeContracts;
	FPlacementGraphs Layout;
	if (!Layout.Build(false)) return false;
	auto* Root = Layout.Left.Graph;
	const FSoftObjectPath OldPath(Root);
	const auto Step = StepTag(*Root, TEXT("Placement.First"));
	const auto Shared = StepTag(*Layout.Child.Graph, TEXT("First"));
	const auto Alias = FQuestTagComposer::ResolveStateFactTag(Shared, EQuestStateLeaf::Blocked);
	FSimpleQuestSaveSnapshot Saved;
	{
		const FQuestWorld Game;
		API::StartQuestline(Game.World, Root);
		API::SetQuestBlocked(Game.World, Step);
		if (API::TryCaptureWithoutAdvancing(Game.World, Saved) != EQuestSnapshotCaptureResult::Captured ||
			Saved.WorldFacts.FindRef(Alias) != 1) return false;
	}
	FSimpleQuestSaveSnapshot Passive;
	{
		auto& Setting = GetMutableDefault<USimpleQuestSettings>()->QuestManagerClass;
		const TGuardValue<TSoftClassPtr<UQuestManagerSubsystem>> ManagerClass(Setting, UQuestManagerExtensionProbe::StaticClass());
		const FQuestWorld Game;
		CastChecked<UQuestManagerExtensionProbe>(Game.Instance->GetSubsystem<UQuestManagerSubsystem>())->Extra = OldPath;
		if (API::TryCaptureWithoutAdvancing(Game.World, Passive) != EQuestSnapshotCaptureResult::Captured ||
		    !Passive.ActiveGraphs.Contains(OldPath) || !Passive.RequiredPlacements.IsEmpty()) return false;
	}
	if (!Root->Rename(nullptr, CreatePackage(*(TEXT("/Temp/") + UniqueName())), REN_DoNotDirty) ||
		!TestTrue(TEXT("Old path redirects to the moved root"), OldPath != FSoftObjectPath(Root) &&
			OldPath.ResolveObject() == Root && Saved.ActiveGraphs.Contains(OldPath))) return false;
	for (bool ManualFirst : {false, true})
	{
		const FQuestWorld Idle;
		auto Duplicate = Passive;
		Duplicate.ActiveGraphs.Add(FSoftObjectPath(Root));
		TestFalse(TEXT("Two saved roots cannot own one asset"), API::TryApplyQuestSnapshot(Idle.World, Duplicate));
		if (!API::TryApplyQuestSnapshot(Idle.World, Passive)) return false;
		if (!ManualFirst) API::RestoreQuestGraphs(Idle.World);
		API::RestoreQuestline(Idle.World, Root);
		FString Failure;
		TestTrue(TEXT("Manual restore accounts for a moved passive graph"), API::IsQuestRestoreComplete(Idle.World, Failure));
		if (ManualFirst) API::RestoreQuestGraphs(Idle.World);
		TestTrue(TEXT("Both orders settle the same root"), API::IsQuestRestoreComplete(Idle.World, Failure));
		TestNull(TEXT("Restoring the listener does not start a quest"), API::GetActiveObjectiveForTag(Idle.World, Step));
	}
	for (bool Manual : {false, true})
	{
		const FQuestWorld Reader;
		if (Manual)
		{
			if (!API::TryApplyQuestSnapshot(Reader.World, Saved)) return false;
			API::RestoreQuestline(Reader.World, Root);
			FString Reason;
			if (!TestTrue(TEXT("Restored manually through the current path"), API::IsQuestRestoreComplete(Reader.World, Reason))) return false;
		}
		else if (!RestoreChecked(*this, Reader.World, Saved)) return false;
		TestEqual(TEXT("Moving a graph does not duplicate its block"), Reader.Instance->GetSubsystem<UWorldStateSubsystem>()->GetFactValue(Alias), 1);
		API::ClearQuestBlocked(Reader.World, Step);
		TestTrue(TEXT("All views release the block"), !API::IsQuestBlocked(Reader.World, Step) && !API::IsQuestBlocked(Reader.World, Shared));
		FSimpleQuestSaveSnapshot Next;
		if (API::TryCaptureWithoutAdvancing(Reader.World, Next) != EQuestSnapshotCaptureResult::Captured) return false;
		TestTrue(TEXT("Next save uses the live path"), Next.ActiveGraphs.Contains(FSoftObjectPath(Root)) && !Next.ActiveGraphs.Contains(OldPath));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRootLiveOwners, "SimpleQuest.Runtime.Contract.LiveOwners", QuestCompilePublicationTests::Flags)
bool FQuestRootLiveOwners::RunTest(const FString&)
{
	using namespace QuestRuntimeContracts;
	FPlacementGraphs Layout;
	if (!Layout.Build(false)) return false;
	const auto Live = FQuestTagComposer::ResolveStateFactTag(Layout.Child.Graph->GetIdentityTag(), EQuestStateLeaf::Live);
	// Legacy level code may request every asset, including a child only present as an alias.
	for (bool Late : {true, false})
	{
		const FQuestWorld Game;
		API::StartQuestline(Game.World, Layout.Left.Graph);
		FSimpleQuestSaveSnapshot Saved;
		if (API::TryCaptureWithoutAdvancing(Game.World, Saved) != EQuestSnapshotCaptureResult::Captured ||
		    Saved.ActiveGraphs.Contains(FSoftObjectPath(Layout.Child.Graph)) || !API::TryApplyQuestSnapshot(Game.World, Saved)) return false;
		if (!Late) API::RestoreQuestline(Game.World, Layout.Child.Graph);
		API::RestoreQuestGraphs(Game.World);
		if (Late) API::RestoreQuestline(Game.World, Layout.Child.Graph);
		FString Failure;
		if (!API::IsQuestRestoreComplete(Game.World, Failure))
		{
			AddError(TEXT("An unrelated manual request must not change snapshot ownership. ") + Failure);
			continue;
		}
		TestTrue(TEXT("The linked owner is intact"), API::TryCaptureWithoutAdvancing(Game.World, Saved) ==
			EQuestSnapshotCaptureResult::Captured && Saved.WorldFacts.FindRef(Live) == 1);
	}
	// Manual restore may resume A (including custom objectives) before B attaches.
	for (bool Reverse : {false, true})
	{
		const FQuestWorld Game;
		auto* A = Reverse ? Layout.Right.Graph : Layout.Left.Graph;
		auto* B = Reverse ? Layout.Left.Graph : Layout.Right.Graph;
		const auto First = StepTag(*A, TEXT("Placement.First"));
		const auto Second = StepTag(*B, TEXT("Placement.First"));
		API::StartQuestline(Game.World, A);
		API::StartQuestline(Game.World, B);
		FSimpleQuestSaveSnapshot Saved;
		if (API::TryCaptureWithoutAdvancing(Game.World, Saved) != EQuestSnapshotCaptureResult::Captured ||
		    Saved.WorldFacts.FindRef(Live) != 2 || !API::TryApplyQuestSnapshot(Game.World, Saved)) return false;
		API::RestoreQuestline(Game.World, A);
		if (!CompleteInstance(API::GetActiveObjectiveForTag(Game.World, First),
		    FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) return false;
		TestEqual(TEXT("A finished while B is pending"), Game.Instance->GetSubsystem<UWorldStateSubsystem>()->GetFactValue(Live), 1);
		API::RestoreQuestline(Game.World, B);
		FString Failure;
		if (!API::IsQuestRestoreComplete(Game.World, Failure))
		{
			AddError(TEXT("B must validate against the saved contributions. ") + Failure);
			continue;
		}
		TestNull(TEXT("A stays completed"), API::GetActiveObjectiveForTag(Game.World, First));
		TestNotNull(TEXT("B resumed"), API::GetActiveObjectiveForTag(Game.World, Second));
		TestTrue(TEXT("The next snapshot contains only B's contribution"),
		    API::TryCaptureWithoutAdvancing(Game.World, Saved) == EQuestSnapshotCaptureResult::Captured && Saved.WorldFacts.FindRef(Live) == 1);
	}
	for (bool Direct : {false, true})
	{
		const FQuestWorld Source;
		API::StartQuestline(Source.World, Layout.Child.Graph);
		if (!Direct) API::EndQuestlineRun(Source.World, Layout.Child.Graph);
		API::StartQuestline(Source.World, Layout.Left.Graph);
		API::StartQuestline(Source.World, Layout.Right.Graph);
		FSimpleQuestSaveSnapshot Checkpoint;
		if (API::TryCaptureWithoutAdvancing(Source.World, Checkpoint) != EQuestSnapshotCaptureResult::Captured ||
		    !TestTrue(TEXT("Standalone graph is in the snapshot"), Checkpoint.ActiveGraphs.Contains(FSoftObjectPath(Layout.Child.Graph))) ||
		    !TestEqual(TEXT("Only the running copies count"), Checkpoint.WorldFacts.FindRef(Live), Direct ? 3 : 2)) return false;
		for (bool Reverse : {false, true})
		{
			if (Reverse) Algo::Reverse(Checkpoint.ActiveGraphs);
			const FQuestWorld Reader;
			if (!RestoreChecked(*this, Reader.World, Checkpoint)) return false;
			auto* Facts = Reader.Instance->GetSubsystem<UWorldStateSubsystem>();
			API::EndQuestlineRun(Reader.World, Layout.Child.Graph);
			TestEqual(TEXT("A standalone stop leaves both linked copies"), Facts->GetFactValue(Live), 2);
			API::EndQuestlineRun(Reader.World, Layout.Left.Graph);
			TestEqual(TEXT("One linked copy remains live"), Facts->GetFactValue(Live), 1);
			API::EndQuestlineRun(Reader.World, Layout.Right.Graph);
			TestEqual(TEXT("All copies stopped"), Facts->GetFactValue(Live), 0);
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestBlockAliasCounts, "SimpleQuest.Runtime.Contract.BlockAliases", QuestCompilePublicationTests::Flags)
bool FQuestBlockAliasCounts::RunTest(const FString&)
{
	using namespace QuestRuntimeContracts;
	FPlacementGraphs Layout;
	if (!Layout.Build(false)) return false;
	const auto Child = StepTag(*Layout.Child.Graph, TEXT("First"));
	const auto Alias = FQuestTagComposer::ResolveStateFactTag(Child, EQuestStateLeaf::Blocked);
	for (bool Reverse : {false, true})
	{
		const FQuestWorld Source;
		const auto A = StepTag(*Layout.Left.Graph, TEXT("Placement.First"));
		const auto B = StepTag(*Layout.Right.Graph, TEXT("Placement.First"));
		API::StartQuestline(Source.World, Reverse ? Layout.Right.Graph : Layout.Left.Graph);
		API::StartQuestline(Source.World, Reverse ? Layout.Left.Graph : Layout.Right.Graph);
		API::SetQuestBlocked(Source.World, A);
		API::SetQuestBlocked(Source.World, B);
		FSimpleQuestSaveSnapshot Checkpoint;
		if (API::TryCaptureWithoutAdvancing(Source.World, Checkpoint) != EQuestSnapshotCaptureResult::Captured ||
			!TestEqual(TEXT("Two placements share the alias"), Checkpoint.WorldFacts.FindRef(Alias), 2)) return false;
		{
			const FQuestWorld Manual;
			if (!API::TryApplyQuestSnapshot(Manual.World, Checkpoint)) return false;
			API::RestoreQuestline(Manual.World, Reverse ? Layout.Right.Graph : Layout.Left.Graph);
			API::ClearQuestBlocked(Manual.World, Reverse ? B : A);
			API::RestoreQuestline(Manual.World, Reverse ? Layout.Left.Graph : Layout.Right.Graph);
			FString Reason;
			TestTrue(TEXT("Clearing A before attaching B does not invalidate B"), API::IsQuestRestoreComplete(Manual.World, Reason));
			TestEqual(TEXT("B still owns its block"), Manual.Instance->GetSubsystem<UWorldStateSubsystem>()->GetFactValue(Alias), 1);
		}
		const FQuestWorld Reader;
		auto Short = Checkpoint;
		Short.WorldFacts[Alias] = 1;
		TestFalse(TEXT("The same contribution cannot satisfy both roots"), API::TryApplyQuestSnapshot(Reader.World, Short, false));
		auto* Facts = Reader.Instance->GetSubsystem<UWorldStateSubsystem>();
		for (int32 Repeat = 0; Repeat < 2; ++Repeat)
		{
			if (!RestoreChecked(*this, Reader.World, Checkpoint)) return false;
			TestEqual(TEXT("Restored both owners"), Facts->GetFactValue(Alias), 2);
			API::ClearQuestBlocked(Reader.World, Reverse ? B : A);
			TestEqual(TEXT("One owner left"), Facts->GetFactValue(Alias), 1);
			API::ClearQuestBlocked(Reader.World, Reverse ? A : B);
			TestEqual(TEXT("No owners left"), Facts->GetFactValue(Alias), 0);
		}
	}
	return !HasAnyErrors();
}

#endif

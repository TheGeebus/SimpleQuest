// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestPlacementFixture.h"
#include "Tests/QuestOperationLifetimeTestSupport.h"
#include "ISimpleQuestEditorModule.h"
#include "Events/QuestEndedEvent.h"
#include "Misc/ScopeExit.h"
#include "Nodes/QuestlineNode_Knot.h"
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

#endif

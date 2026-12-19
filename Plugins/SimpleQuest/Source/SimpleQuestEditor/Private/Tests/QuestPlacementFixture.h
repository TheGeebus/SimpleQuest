// SPDX-License-Identifier: MIT

#pragma once

#if WITH_DEV_AUTOMATION_TESTS

#include "Components/QuestTriggerComponent.h"
#include "Misc/AutomationTest.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Tests/QuestOperationTestObjects.h"
#include "Tests/QuestGraphFixture.h"
#include "Tests/QuestRuntimeFixture.h"
#include "TimerManager.h"
#include "Utilities/QuestlineGraphCompiler.h"
#include "UObject/UnrealType.h"

namespace QuestCompilePublicationTests
{
	inline constexpr auto Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	inline FString UniqueName()
	{
		return TEXT("CompilePublication_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	}

	template <typename T>
	inline T* AddNode(UEdGraph& Graph)
	{
		FGraphNodeCreator<T> Creator(Graph);
		T* Node = Creator.CreateNode();
		Creator.Finalize();
		return Node;
	}

	using QuestTestFixtures::StepTag;
	using QuestTestFixtures::FQuestWorld;
	using QuestTestFixtures::CompleteInstance;

	inline void SetReplay(UQuestlineGraph& Graph, bool bEnabled)
	{
		const auto* Replay = FindFProperty<FEnumProperty>(UQuestlineGraph::StaticClass(), TEXT("ResettableReplay"));
		check(Replay);
		Replay->GetUnderlyingProperty()->SetIntPropertyValue(Replay->ContainerPtrToValuePtr<void>(&Graph),
			static_cast<uint64>(bEnabled ? EResettableReplay::Enabled : EResettableReplay::Disabled));
		Graph.MarkPackageDirty();
	}

	inline UEdGraphNode* EntryOf(UEdGraph& Graph)
	{
		TArray<UQuestlineNode_Entry*> Entries;
		Graph.GetNodesOfClass(Entries);
		return Entries.Num() == 1 ? Entries[0] : nullptr;
	}

	inline bool Wire(UEdGraphNode* From, FName Output, UEdGraphNode* To, FName Input)
	{
		return From && To && From->GetSchema()->TryCreateConnection(
			From->FindPin(Output, EGPD_Output), To->FindPin(Input, EGPD_Input));
	}

	// Compile fixtures also exercise legacy and anonymous nodes. Only opt in for saveable graphs.
	// PostPlacedNewNode would reset authored labels, so supply just the missing identities here.
	inline void AssignMissingPlacementIds(UQuestlineGraph& Graph)
	{
		for (UEdGraphNode* Node : Graph.QuestlineEdGraph->Nodes)
		{
			if (auto* Placement = Cast<UQuestlineNodeBase>(Node); Placement && !Placement->QuestGuid.IsValid())
				Placement->QuestGuid = FGuid::NewGuid();
		}
	}

	inline bool RestoreChecked(FAutomationTestBase& Test, const UObject* World, const FSimpleQuestSaveSnapshot& Snapshot)
	{
		if (!Test.TestTrue(TEXT("The snapshot was accepted"), USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(World, Snapshot))) return false;
		USimpleQuestBlueprintLibrary::RestoreQuestGraphs(World);
		FString Failure;
		if (USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(World, Failure)) return true;
		Test.AddError(FString::Printf(TEXT("Restore did not finish: %s"), *Failure));
		return false;
	}

	inline UQuestlineNode_Step* StartFirst(UQuestlineGraph& Graph)
	{
		auto* Root = Graph.QuestlineEdGraph.Get();
		TArray<UQuestlineNode_Step*> Steps;
		Root->GetNodesOfClass(Steps);
		return Steps.Num() == 2 && Wire(EntryOf(*Root), TEXT("Entered"), Steps[0], TEXT("Activate")) ? Steps[0] : nullptr;
	}

	// Reuse the same compiled placement across sessions and restore contracts.
	struct FCountingGraph
	{
		explicit FCountingGraph(FGuid InIdentity = FGuid::NewGuid())
			: Identity(InIdentity), Source(*(TEXT("/Temp/Counting_") + Identity.ToString(EGuidFormats::Digits))) {}
		const FGuid Identity;
		QuestTestFixtures::FCompileFixture Source;
		FGameplayTag Tag;
		bool Build(TSubclassOf<UCountingQuestObjective> ObjectiveClass = UCountingQuestObjective::StaticClass(), bool bCountToThree = true)
		{
			Source.Graph->SetQuestlineID(TEXT("Counting_") + Identity.ToString(EGuidFormats::Digits));
			auto* First = StartFirst(*Source.Graph);
			if (!First) return false;
			First->ObjectiveClass = ObjectiveClass;
			First->QuestGuid = Identity;
			if (bCountToThree) First->NumberOfElements = 3;
			FQuestlineGraphCompiler Compiler;
			if (!Compiler.Compile(Source.Graph)) return false;
			Tag = StepTag(*Source.Graph, TEXT("First"));
			return Tag.IsValid();
		}
		UCountingQuestObjective* Get(const FQuestWorld& Game) const
		{
			return Cast<UCountingQuestObjective>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag));
		}
		UCountingQuestObjective* Start(const FQuestWorld& Game) const
		{
			USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
			return Get(Game);
		}
	};

	inline UQuestTriggerComponent* SpawnTrigger(UWorld& World, const FGameplayTagContainer& Watched, bool AdvanceFrame = true)
	{
		auto* Owner = World.SpawnActor<AActor>();
		auto* Trigger = NewObject<UQuestTriggerComponent>(Owner);
		Trigger->AddTagsToTrigger(Watched);
		Owner->AddInstanceComponent(Trigger);
		Trigger->RegisterComponent();
		if (!Trigger->HasBeenInitialized()) static_cast<UActorComponent*>(Trigger)->InitializeComponent();
		if (!Owner->HasActorBegunPlay()) Owner->DispatchBeginPlay();
		if (AdvanceFrame) World.GetTimerManager().Tick(0.01f);
		return Trigger;
	}

	struct FPlacementGraphs
	{
		QuestTestFixtures::FCompileFixture Child{*(TEXT("/Temp/") + UniqueName())};
		QuestTestFixtures::FCompileFixture Left{*(TEXT("/Temp/") + UniqueName())};
		QuestTestFixtures::FCompileFixture Right{*(TEXT("/Temp/") + UniqueName())};
		bool Build(bool Sequence)
		{
			Child.Graph->SetQuestlineID(UniqueName());
			auto* First = StartFirst(*Child.Graph);
			if (!First) return false;
			First->ObjectiveClass = UQuestEditingObjectiveProbe::StaticClass();
			SetReplay(*Child.Graph, true);
			if (!Sequence) First->TargetClasses.Add(TSoftClassPtr<AActor>(AActor::StaticClass()));
			else
			{
				TArray<UQuestlineNode_Step*> Steps;
				Child.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
				if (Steps.Num() != 2 || !Wire(First, TEXT("Any Outcome"), Steps[1], TEXT("Activate"))) return false;
			}
			AssignMissingPlacementIds(*Child.Graph);
			FQuestlineGraphCompiler Compiler;
			if (!Compiler.Compile(Child.Graph)) return false;
			for (UQuestlineGraph* Graph : {Left.Graph, Right.Graph})
			{
				Graph->SetQuestlineID(UniqueName());
				auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(*Graph->QuestlineEdGraph);
				Placement->NodeLabel = INVTEXT("Placement");
				Placement->LinkedGraph = Child.Graph;
				AssignMissingPlacementIds(*Graph);
				if (!Wire(EntryOf(*Graph->QuestlineEdGraph), TEXT("Entered"), Placement, TEXT("Activate")) || !Compiler.Compile(Graph)) return false;
			}
			return true;
		}
	};
}

#endif

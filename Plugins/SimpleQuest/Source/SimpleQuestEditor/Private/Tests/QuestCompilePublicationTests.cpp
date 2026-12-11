// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "EdGraph/EdGraph.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Framework/Commands/InputBindingManager.h"
#include "Framework/Commands/UICommandList.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/Utility/QuestlineNode_AddFact.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/Types/QuestResolutionRecord.h"
#include "Rewards/XPReward.h"
#include "Rewards/RewardSetDataAsset.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Tests/QuestCompileRewardObserver.h"
#include "Tests/QuestGraphFixture.h"
#include "Toolkit/QuestlineGraphEditor.h"
#include "UObject/Linker.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "Utilities/QuestlineGraphCompiler.h"

namespace QuestCompilePublicationTests
{
	constexpr auto Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	FString UniqueName()
	{
		return TEXT("CompilePublication_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	}

	template <typename T>
	T* AddNode(UEdGraph& Graph)
	{
		FGraphNodeCreator<T> Creator(Graph);
		T* Node = Creator.CreateNode();
		Creator.Finalize();
		return Node;
	}

	FGameplayTag StepTag(const UQuestlineGraph& Graph, const TCHAR* Label)
	{
		return FGameplayTag::RequestGameplayTag(
			FName(Graph.GetCompiledIdentityTag().ToString() + TEXT(".") + Label), false);
	}

	struct FQuestWorld
	{
		TStrongObjectPtr<UGameInstance> Instance{NewObject<UGameInstance>(GEngine)};
		UWorld* World;

		FQuestWorld()
		{
			Instance->InitializeStandalone();
			World = Instance->GetWorld();
		}

		~FQuestWorld()
		{
			if (!World) return;
			Instance->Shutdown();
			GEngine->DestroyWorldContext(World);
			World->DestroyWorld(false);
		}

		bool IsActive(const UQuestlineGraph& Graph, const TCHAR* Label) const
		{
			return USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(World, StepTag(Graph, Label)) != nullptr;
		}
	};

	bool IsStepActive(UQuestlineGraph& Graph, const TCHAR* Expected, const TCHAR* Other)
	{
		const FQuestWorld Game;
		if (!Game.World) return false;
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, &Graph);
		return Game.IsActive(Graph, Expected) && !Game.IsActive(Graph, Other);
	}

	void SetReplay(UQuestlineGraph& Graph, bool bEnabled)
	{
		const auto* Replay = FindFProperty<FEnumProperty>(UQuestlineGraph::StaticClass(), TEXT("ResettableReplay"));
		check(Replay);
		Replay->GetUnderlyingProperty()->SetIntPropertyValue(Replay->ContainerPtrToValuePtr<void>(&Graph),
			static_cast<uint64>(bEnabled ? EResettableReplay::Enabled : EResettableReplay::Disabled));
		Graph.MarkPackageDirty();
	}

	bool CheckReplay(FAutomationTestBase& Test, UQuestlineGraph& Graph, const TCHAR* Label, bool bCanReplay)
	{
		const FQuestWorld Game;
		if (!Test.TestNotNull(TEXT("Start a game world"), Game.World)) return false;
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, &Graph);
		const bool bStarted = Test.TestTrue(TEXT("The published step starts in a new world"), Game.IsActive(Graph, Label));
		USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, &Graph);
		const bool bEnded = Test.TestFalse(TEXT("End Questline releases the active Objective"), Game.IsActive(Graph, Label));
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, &Graph);
		return Test.TestEqual(TEXT("Restart follows the last successful compile"), Game.IsActive(Graph, Label), bCanReplay)
			&& bStarted && bEnded;
	}

	bool SaveThroughEditor(UAssetEditorSubsystem& Editors, UQuestlineGraph& Graph)
	{
		IAssetEditorInstance* Instance = Editors.FindEditorForAsset(&Graph, false);
		const auto Save = FInputBindingManager::Get().FindCommandInContext(TEXT("AssetEditor"), TEXT("SaveAsset"));
		TGuardValue<bool> ScriptSave(GIsRunningUnattendedScript, true);
		return Instance && Save && static_cast<FQuestlineGraphEditor*>(Instance)->GetToolkitCommands()->TryExecuteAction(Save.ToSharedRef());
	}
}


namespace QuestCompilePublicationTests
{
	UEdGraphNode* EntryOf(UEdGraph& Graph)
	{
		TArray<UQuestlineNode_Entry*> Entries;
		Graph.GetNodesOfClass(Entries);
		return Entries.Num() == 1 ? Entries[0] : nullptr;
	}

	bool Wire(UEdGraphNode* From, FName Output, UEdGraphNode* To, FName Input)
	{
		return From && To && From->GetSchema()->TryCreateConnection(
			From->FindPin(Output, EGPD_Output), To->FindPin(Input, EGPD_Input));
	}

	UQuestlineNode_Step* StartFirst(UQuestlineGraph& Graph)
	{
		auto* Root = Graph.QuestlineEdGraph.Get();
		TArray<UQuestlineNode_Step*> Steps;
		Root->GetNodesOfClass(Steps);
		return Steps.Num() == 2 && Wire(EntryOf(*Root), TEXT("Entered"), Steps[0], TEXT("Activate")) ? Steps[0] : nullptr;
	}

	FGuid AddXP(UQuestlineGraph& Graph, FGameplayTag Outcome, int32 Amount)
	{
		auto* Reward = NewObject<UXPReward>(&Graph);
		Reward->RewardGuid = FGuid::NewGuid();
		FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(Reward, Amount);
		Graph.QuestlineRewards.FindOrAdd(Outcome).Rewards.Add(Reward);
		return Reward->RewardGuid;
	}

	bool Complete(const FQuestWorld& Game, const UQuestlineGraph& Graph, const TCHAR* Label, FGameplayTag Solved)
	{
		auto* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, StepTag(Graph, Label));
		auto* Function = Objective ? Objective->FindFunction(TEXT("CompleteObjectiveWithOutcome")) : nullptr;
		const auto* Field = Function ? FindFProperty<FStructProperty>(Function, TEXT("OutcomeTag")) : nullptr;
		if (!Field) return false;
		FStructOnScope Arguments(Function);
		*Field->ContainerPtrToValuePtr<FGameplayTag>(Arguments.GetStructMemory()) = Solved;
		Objective->ProcessEvent(Function, Arguments.GetStructMemory());
		return true;
	}

	void ObserveXP(const FQuestWorld& Game, UQuestCompileRewardObserver& Observer, FGuid Reward)
	{
		Observer.ExpectedReward = Reward;
		Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(
			FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Reward.Experience")),
			&Observer, &UQuestCompileRewardObserver::OnReward);
	}
}

// REQ-NARRATIVE-AUTHORING. The saved draft and the last runnable version must survive an invalid Objective.
IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestCompilePreservesPublication, "SimpleQuest.Compile.FailedSavePreservesPublication",
	QuestCompilePublicationTests::Flags)
void FQuestCompilePreservesPublication::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = { TEXT("ReplayEnabledDraftDisabled"), TEXT("ReplayDisabledDraftEnabled") };
	Commands = { TEXT("InitiallyEnabled"), TEXT("InitiallyDisabled") };
}

bool FQuestCompilePreservesPublication::RunTest(const FString& Parameters)
{
	using namespace QuestCompilePublicationTests;
	const FString PackageName = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/QL_CompileFixture");
	QuestTestFixtures::FCompileFixture Fixture(*PackageName);
	Fixture.Graph->SetQuestlineID(UniqueName());
	const bool bInitiallyEnabled = Parameters == TEXT("InitiallyEnabled");
	SetReplay(*Fixture.Graph, bInitiallyEnabled);

	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	UPackage* ReadPackage = CreatePackage(*(TEXT("/Temp/") + UniqueName()));
	ON_SCOPE_EXIT
	{
		Editors->CloseAllEditorsForAsset(Fixture.Graph);
		ResetLoaders(ReadPackage);
		ResetLoaders(Fixture.Package);
		FAssetRegistryModule::PackageDeleted(Fixture.Package);
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};

	TArray<UQuestlineNode_Entry*> Entries;
	TArray<UQuestlineNode_Step*> Steps;
	auto* EdGraph = Fixture.Graph->QuestlineEdGraph.Get();
	EdGraph->GetNodesOfClass(Entries);
	EdGraph->GetNodesOfClass(Steps);
	if (!TestTrue(TEXT("Fixture has one Entry and two steps"), Entries.Num() == 1 && Steps.Num() == 2)) return false;
	UEdGraphPin* Entered = Entries[0]->FindPinChecked(TEXT("Entered"));
	UEdGraphPin* FirstIn = Steps[0]->FindPinChecked(TEXT("Activate"));
	UEdGraphPin* SecondIn = Steps[1]->FindPinChecked(TEXT("Activate"));
	if (!TestTrue(TEXT("Wire Entry to First"), EdGraph->GetSchema()->TryCreateConnection(Entered, FirstIn))) return false;
	FAssetRegistryModule::AssetCreated(Fixture.Graph);
	if (!TestTrue(TEXT("Open the actual quest editor"), Editors->OpenEditorForAsset(Fixture.Graph))) return false;
	if (!TestTrue(TEXT("Save the working graph"), SaveThroughEditor(*Editors, *Fixture.Graph)
		&& IFileManager::Get().FileExists(*Filename))) return false;

	const FName First = StepTag(*Fixture.Graph, TEXT("First")).GetTagName();
	const uint32 SuccessfulHash = Fixture.Graph->GetCompiledSourceHash();
	const UQuestNodeBase* PublishedFirst = Fixture.Graph->GetCompiledNodes().FindRef(First).Get();
	if (!TestTrue(TEXT("Initial save publishes the First route"), PublishedFirst && SuccessfulHash
		&& Fixture.Graph->GetEntryNodeTags() == TArray<FName>{ First })) return false;

	const TCHAR* Missing = TEXT("/Game/SimpleQuestAutomation/MissingObjective.MissingObjective_C");
	SetReplay(*Fixture.Graph, !bInitiallyEnabled);
	Steps[1]->Modify();
	Steps[1]->ObjectiveClass = TSoftClassPtr<UQuestObjective>(FSoftObjectPath(Missing));
	AddExpectedError(TEXT("cannot use Objective Class"), EAutomationExpectedErrorFlags::Contains, 0);
	TestTrue(TEXT("Save preserves the broken draft"), SaveThroughEditor(*Editors, *Fixture.Graph));
	TestEqual(TEXT("Save retains the compiled entry route"), Fixture.Graph->GetEntryNodeTags(), TArray<FName>{ First });
	TestTrue(TEXT("The previous compiled First still belongs to the asset"),
		Fixture.Graph->GetCompiledNodes().FindRef(First).Get() == PublishedFirst && PublishedFirst->GetOuter() == Fixture.Graph);
	TestEqual(TEXT("Only a successful compile changes the published hash"), Fixture.Graph->GetCompiledSourceHash(), SuccessfulHash);

	Editors->CloseAllEditorsForAsset(Fixture.Graph);
	{
		FLinkerInstancingContext Instancing;
		Instancing.AddPackageMapping(Fixture.Package->GetFName(), ReadPackage->GetFName());
		UPackage* Loaded = LoadPackage(ReadPackage, *PackageName, LOAD_None, nullptr, &Instancing);
		auto* Reopened = Loaded ? FindObjectFast<UQuestlineGraph>(Loaded, Fixture.Graph->GetFName()) : nullptr;
		if (!TestTrue(TEXT("Load an independent asset from disk"), Reopened && Reopened != Fixture.Graph)) return false;
		ON_SCOPE_EXIT
		{
			Editors->CloseAllEditorsForAsset(Reopened);
			FAssetRegistryModule::PackageDeleted(ReadPackage);
			Reopened->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional);
		};

		TArray<UQuestlineNode_Step*> ReopenedSteps;
		Reopened->QuestlineEdGraph->GetNodesOfClass(ReopenedSteps);
		TestTrue(TEXT("The unresolved Objective was saved with the draft"), ReopenedSteps.Num() == 2
			&& ReopenedSteps[1]->ObjectiveClass.ToSoftObjectPath().ToString() == Missing);
		TestEqual(TEXT("The saved asset keeps the successful compile hash"), Reopened->GetCompiledSourceHash(), SuccessfulHash);
		TestTrue(TEXT("The saved diagnostic names the step and the missing Objective"), Reopened->LastCompileErrors.ContainsByPredicate(
			[Missing](const FString& Error) { return Error.Contains(TEXT("Second")) && Error.Contains(Missing); }));
		CheckReplay(*this, *Reopened, TEXT("First"), bInitiallyEnabled);
	}

	Steps[1]->ObjectiveClass = UCountingQuestObjective::StaticClass();
	Entered->BreakLinkTo(FirstIn);
	if (!TestTrue(TEXT("Change the entry route to Second"), EdGraph->GetSchema()->TryCreateConnection(Entered, SecondIn))) return false;
	FQuestlineGraphCompiler Compiler;
	TestTrue(TEXT("Repair publishes the new route"), Compiler.Compile(Fixture.Graph)
		&& IsStepActive(*Fixture.Graph, TEXT("Second"), TEXT("First")));
	TestTrue(TEXT("Successful compile clears the last error"), Fixture.Graph->LastCompileErrors.IsEmpty());
	CheckReplay(*this, *Fixture.Graph, TEXT("Second"), !bInitiallyEnabled);
	return true;
}

// REQ-NARRATIVE-AUTHORING. An invalid first compile under a fresh ID keeps the previous runnable model.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompileLateErrorPreservesPublication, "SimpleQuest.Compile.LateErrorPreservesPublication",
	QuestCompilePublicationTests::Flags)
bool FQuestCompileLateErrorPreservesPublication::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	auto* Quest = AddNode<UQuestlineNode_Quest>(*Root);
	auto* InnerExit = AddNode<UQuestlineNode_Exit>(*Quest->GetInnerGraph());
	auto* OuterExit = AddNode<UQuestlineNode_Exit>(*Root);
	InnerExit->OutcomeTag = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"), false);
	OuterExit->OutcomeTag = InnerExit->OutcomeTag;
	Quest->RebuildOutcomePinsFromInnerGraph();

	UEdGraphPin* Any = Quest->FindPin(TEXT("Any Outcome"), EGPD_Output);
	UEdGraphPin* Solved = Quest->FindPin(InnerExit->OutcomeTag.GetTagName(), EGPD_Output);
	UEdGraphPin* Exit = OuterExit->FindPinChecked(TEXT("Outcome"), EGPD_Input);
	if (!TestTrue(TEXT("Fixture has a named and an any-outcome path"), Any && Solved && InnerExit->OutcomeTag.IsValid())) return false;
	Any->MakeLinkTo(Exit);
	TArray<UQuestlineNode_Entry*> Entries;
	TArray<UQuestlineNode_Step*> Steps;
	Root->GetNodesOfClass(Entries);
	Root->GetNodesOfClass(Steps);
	if (!TestTrue(TEXT("The original graph has an entry route"), Entries.Num() == 1 && Steps.Num() == 2
		&& Root->GetSchema()->TryCreateConnection(Entries[0]->FindPinChecked(TEXT("Entered")), Steps[0]->FindPinChecked(TEXT("Activate")))))
	{
		return false;
	}

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the original quest"), Compiler.Compile(Fixture.Graph))) return false;
	const uint32 SuccessfulHash = Fixture.Graph->GetCompiledSourceHash();
	const auto OldNodes = Fixture.Graph->GetCompiledNodes();
	const auto OldTags = Fixture.Graph->GetCompiledQuestTags();
	const FName OldIdentity = Fixture.Graph->GetCompiledIdentityTag();
	const FString NewID = UniqueName();
	Fixture.Graph->SetQuestlineID(NewID);
	const FName FreshIdentity(TEXT("SimpleQuest.Questline.") + NewID);
	TestFalse(TEXT("The new ID has never been registered"), FGameplayTag::RequestGameplayTag(FreshIdentity, false).IsValid());

	// Like the source importer, add the second wire directly so the late compiler check sees both paths.
	Solved->MakeLinkTo(Exit);
	Quest->NodeLabel = FText::FromString(TEXT("RenamedQuest"));
	AddExpectedError(TEXT("reaches a questline end node"), EAutomationExpectedErrorFlags::Contains, 2);
	TestFalse(TEXT("The first compile rejects overlapping exits"), Compiler.Compile(Fixture.Graph));
	TestFalse(TEXT("Compiling the same candidate again also rejects overlapping exits"), Compiler.Compile(Fixture.Graph));
	TestFalse(TEXT("The rejected ID was never registered"), FGameplayTag::RequestGameplayTag(FreshIdentity, false).IsValid());
	TestEqual(TEXT("The previous identity is retained"), Fixture.Graph->GetCompiledIdentityTag(), OldIdentity);
	TestTrue(TEXT("The previous route still starts in a new game"), IsStepActive(*Fixture.Graph, TEXT("First"), TEXT("Second")));
	TestEqual(TEXT("The successful compile hash is retained"), Fixture.Graph->GetCompiledSourceHash(), SuccessfulHash);
	TestEqual(TEXT("The previous compiled node count is retained"), Fixture.Graph->GetCompiledNodes().Num(), OldNodes.Num());
	for (const auto& [Tag, PublishedNode] : OldNodes)
	{
		TestTrue(TEXT("The previous compiled node object is retained"), Fixture.Graph->GetCompiledNodes().FindRef(Tag) == PublishedNode);
	}
	TestEqual(TEXT("Only successful compile tags are exposed"), Fixture.Graph->GetCompiledQuestTags(), OldTags);
	TestTrue(TEXT("A failed compile reports no published renames"), Compiler.GetDetectedRenames().IsEmpty());

	return true;
}

// REQ-NARRATIVE-AUTHORING. A first successful compile publishes a real questline completion and reward.
IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestFreshExitPublication, "SimpleQuest.Compile.FreshExitPublishesReward",
	QuestCompilePublicationTests::Flags)
void FQuestFreshExitPublication::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = { TEXT("Standalone"), TEXT("Linked") };
}

bool FQuestFreshExitPublication::RunTest(const FString& Parameters)
{
	using namespace QuestCompilePublicationTests;
	const bool bLinked = Parameters == TEXT("Linked");
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Parent(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	Parent.Graph->SetQuestlineID(UniqueName());

	auto* Root = Source.Graph->QuestlineEdGraph.Get();
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Root);
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	Exit->OutcomeTag = Solved;
	TArray<UQuestlineNode_Entry*> Entries;
	TArray<UQuestlineNode_Step*> Steps;
	Root->GetNodesOfClass(Entries);
	Root->GetNodesOfClass(Steps);
	if (!TestTrue(TEXT("The quest first activates a step and then reaches its exit"), Entries.Num() == 1 && Steps.Num() == 2
		&& Root->GetSchema()->TryCreateConnection(Entries[0]->FindPinChecked(TEXT("Entered")), Steps[0]->FindPinChecked(TEXT("Activate")))
		&& Root->GetSchema()->TryCreateConnection(Steps[0]->FindPinChecked(TEXT("Any Outcome")), Exit->FindPinChecked(TEXT("Outcome")))))
	{
		return false;
	}

	Steps[0]->QuestGuid = FGuid::NewGuid();
	Steps[1]->QuestGuid = FGuid::NewGuid();
	auto* Reward = NewObject<UXPReward>(Source.Graph);
	Reward->RewardGuid = FGuid::NewGuid();
	auto* Amount = FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"));
	if (!TestNotNull(TEXT("The test reward has an amount"), Amount)) return false;
	Amount->SetPropertyValue_InContainer(Reward, 5);
	Source.Graph->QuestlineRewards.FindOrAdd(Solved).Rewards.Add(Reward);

	UQuestlineGraph* Running = Source.Graph;
	const FName SourceIdentity(TEXT("SimpleQuest.Questline.") + Source.Graph->GetQuestlineID());
	FString StepSuffix = TEXT(".First");
	if (bLinked)
	{
		Running = Parent.Graph;
		auto* ParentRoot = Running->QuestlineEdGraph.Get();
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(*ParentRoot);
		Placement->NodeLabel = FText::FromString(TEXT("Placement"));
		Placement->LinkedGraph = Source.Graph;
		Placement->RebuildOutcomePinsFromLinkedGraph();
		Entries.Reset();
		ParentRoot->GetNodesOfClass(Entries);
		if (!TestTrue(TEXT("The parent enters the linked quest"), Entries.Num() == 1
			&& ParentRoot->GetSchema()->TryCreateConnection(Entries[0]->FindPinChecked(TEXT("Entered")), Placement->FindPinChecked(TEXT("Activate")))))
		{
			return false;
		}
		StepSuffix = TEXT(".Placement.First");
	}

	TestFalse(TEXT("The source identity is absent before the first compile"), FGameplayTag::RequestGameplayTag(SourceIdentity, false).IsValid());
	FQuestlineGraphCompiler Compiler;
	for (int32 Attempt = 0; Attempt < 2; ++Attempt)
	{
		if (!TestTrue(TEXT("The candidate compiles"), Compiler.Compile(Running))) return false;
		const FQuestWorld Game;
		if (!TestNotNull(TEXT("Open a game world"), Game.World)) return false;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		const FGameplayTag PublishedSource = FGameplayTag::RequestGameplayTag(SourceIdentity, false);
		TestTrue(TEXT("The source identity is available after publication"), PublishedSource.IsValid());
		Observer->ExpectedReward = Reward->RewardGuid;
		USignalSubsystem* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		if (!TestNotNull(TEXT("The reward bus is running"), Signals)) return false;
		Signals->SubscribeMessage(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Reward.Experience")),
			Observer.Get(), &UQuestCompileRewardObserver::OnReward);

		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Running);
		const FName StepName(Running->GetCompiledIdentityTag().ToString() + StepSuffix);
		auto* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World,
			FGameplayTag::RequestGameplayTag(StepName));
		auto* Complete = Objective ? Objective->FindFunction(TEXT("CompleteObjectiveWithOutcome")) : nullptr;
		const auto* Outcome = Complete ? FindFProperty<FStructProperty>(Complete, TEXT("OutcomeTag")) : nullptr;
		if (!TestNotNull(TEXT("The active Objective can be completed through its Blueprint API"), Outcome)) return false;
		FStructOnScope Arguments(Complete);
		*Outcome->ContainerPtrToValuePtr<FGameplayTag>(Arguments.GetStructMemory()) = Solved;
		Objective->ProcessEvent(Complete, Arguments.GetStructMemory());
		const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		const auto* Record = State ? State->GetQuestResolution(PublishedSource) : nullptr;
		TestTrue(TEXT("One completion is recorded under the source identity with the authored outcome"),
			Record && Record->GetCount() == 1 && Record->GetLatest()->OutcomeTag == Solved);
		TestEqual(TEXT("One completion emits exactly one grant from the authored reward"), Observer->Grants, 1);
	}
	return true;
}

// REQ-NARRATIVE-AUTHORING. A draft cannot release the ID still held by its working version.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompileReservesPublishedID, "SimpleQuest.Compile.FailedSaveReservesPublishedID",
	QuestCompilePublicationTests::Flags)
bool FQuestCompileReservesPublishedID::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString Directory = TEXT("/Game/SimpleQuestAutomation/") + UniqueName();
	const FString PackageA = Directory + TEXT("/QL_Owner");
	QuestTestFixtures::FCompileFixture A(*PackageA);
	QuestTestFixtures::FCompileFixture B(*(Directory + TEXT("/QL_Applicant")));
	const FString OldID = UniqueName();
	const FString NewID = UniqueName();
	A.Graph->SetQuestlineID(OldID);
	A.Graph->MarkPackageDirty();

	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageA, FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	ON_SCOPE_EXIT
	{
		Editors->CloseAllEditorsForAsset(A.Graph);
		ResetLoaders(A.Package);
		FAssetRegistryModule::PackageDeleted(A.Package);
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};

	auto PrepareRoute = [this](QuestTestFixtures::FCompileFixture& Fixture, int32 Index)
	{
		auto* Graph = Fixture.Graph->QuestlineEdGraph.Get();
		TArray<UQuestlineNode_Entry*> Entries;
		TArray<UQuestlineNode_Step*> Steps;
		Graph->GetNodesOfClass(Entries);
		Graph->GetNodesOfClass(Steps);
		if (!TestTrue(TEXT("The graph has an independent working route"), Entries.Num() == 1 && Steps.Num() == 2
			&& Graph->GetSchema()->TryCreateConnection(Entries[0]->FindPinChecked(TEXT("Entered")), Steps[Index]->FindPinChecked(TEXT("Activate")))))
		{
			return static_cast<UQuestlineNode_Step*>(nullptr);
		}
		return Steps[1];
	};
	auto* ObjectiveStep = PrepareRoute(A, 0);
	if (!ObjectiveStep || !PrepareRoute(B, 1)) return false;
	FAssetRegistryModule::AssetCreated(A.Graph);
	if (!TestTrue(TEXT("Save the original owner"), Editors->OpenEditorForAsset(A.Graph) && SaveThroughEditor(*Editors, *A.Graph)))
	{
		return false;
	}
	const FName PublishedID = A.Graph->GetCompiledIdentityTag();
	if (!TestEqual(TEXT("The owner published its original ID"), PublishedID, FName(TEXT("SimpleQuest.Questline.") + OldID))) return false;
	A.Graph->SetQuestlineID(NewID);
	ObjectiveStep->Modify();
	ObjectiveStep->ObjectiveClass = TSoftClassPtr<UQuestObjective>(FSoftObjectPath(TEXT("/Game/SimpleQuestAutomation/MissingObjective.MissingObjective_C")));
	AddExpectedError(TEXT("cannot use Objective Class"), EAutomationExpectedErrorFlags::Contains, 0);
	if (!TestTrue(TEXT("Save and close the renamed draft with a bad Objective"), SaveThroughEditor(*Editors, *A.Graph))) return false;
	Editors->CloseAllEditorsForAsset(A.Graph);

	IAssetRegistry& Registry = FAssetRegistryModule::GetRegistry();
	Registry.ScanFilesSynchronous({Filename}, true);
	const FAssetData SavedOwner = Registry.GetAssetByObjectPath(FSoftObjectPath(A.Graph), true);
	TestEqual(TEXT("The saved draft has the new ID"), SavedOwner.GetTagValueRef<FString>(TEXT("QuestlineEffectiveID")), NewID);
	TestEqual(TEXT("Its published model still owns the old ID"),
		SavedOwner.GetTagValueRef<FString>(TEXT("CompiledIdentityTag")), PublishedID.ToString());

	B.Graph->SetQuestlineID(OldID);
	FQuestlineGraphCompiler Compiler;
	AddExpectedError(TEXT("is already used"), EAutomationExpectedErrorFlags::Contains, 0);
	TestFalse(TEXT("A second asset cannot publish under the old ID"), Compiler.Compile(B.Graph));
	TestTrue(TEXT("The rejected applicant remains unpublished"), B.Graph->GetCompiledIdentityTag().IsNone());

	ObjectiveStep->ObjectiveClass = UCountingQuestObjective::StaticClass();
	if (!TestTrue(TEXT("Save the repaired owner under its new ID"),
		Editors->OpenEditorForAsset(A.Graph) && SaveThroughEditor(*Editors, *A.Graph))) return false;
	Editors->CloseAllEditorsForAsset(A.Graph);
	Registry.ScanFilesSynchronous({Filename}, true);
	if (!TestTrue(TEXT("The applicant can publish after the previous owner has moved"), Compiler.Compile(B.Graph))) return false;

	for (const bool bOwnerFirst : { true, false })
	{
		const FQuestWorld Game;
		if (!TestNotNull(TEXT("Open a game world"), Game.World)) return false;
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, bOwnerFirst ? A.Graph : B.Graph);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, bOwnerFirst ? B.Graph : A.Graph);
		TestTrue(TEXT("The original owner's step starts"), Game.IsActive(*A.Graph, TEXT("First")));
		TestTrue(TEXT("The new owner's step starts independently"), Game.IsActive(*B.Graph, TEXT("Second")));
	}
	return true;
}


// REQ-NARRATIVE-AUTHORING. A linked placement cannot publish another asset's identity or reward.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestLinkedIdentityOwnership, "SimpleQuest.Compile.LinkedIdentityOwnership",
	QuestCompilePublicationTests::Flags)
bool FQuestLinkedIdentityOwnership::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString Dir = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/");
	QuestTestFixtures::FCompileFixture Owner(*(Dir + TEXT("Owner")));
	QuestTestFixtures::FCompileFixture Child(*(Dir + TEXT("Child")));
	QuestTestFixtures::FCompileFixture Parent(*(Dir + TEXT("Parent")));
	const FString OwnerID = UniqueName();
	const FString OldID = UniqueName();
	Owner.Graph->SetQuestlineID(OwnerID);
	Child.Graph->SetQuestlineID(OldID);
	Parent.Graph->SetQuestlineID(UniqueName());
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto Build = [&](UQuestlineGraph& Graph)
	{
		auto* Step = StartFirst(Graph);
		auto* Exit = AddNode<UQuestlineNode_Exit>(*Graph.QuestlineEdGraph);
		Exit->OutcomeTag = Solved;
		return Wire(Step, TEXT("Any Outcome"), Exit, TEXT("Outcome"));
	};
	if (!TestTrue(TEXT("Independent reward routes"), Build(*Owner.Graph) && Build(*Child.Graph))) return false;
	const FGuid OwnerReward = AddXP(*Owner.Graph, Solved, 10);
	const FGuid ChildReward = AddXP(*Child.Graph, Solved, 50);
	auto* Set = NewObject<URewardSetDataAsset>(Child.Package, TEXT("SharedReward"));
	FQuestRewardSet& ChildRewards = Child.Graph->QuestlineRewards.FindChecked(Solved);
	Set->Rewards.Add(ChildRewards.Rewards[0]);
	ChildRewards.Rewards.Reset();
	ChildRewards.RewardSets.Add(Set);
	auto* ParentRoot = Parent.Graph->QuestlineEdGraph.Get();
	for (const TCHAR* Label : {TEXT("FirstPlacement"), TEXT("SecondPlacement")})
	{
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(*ParentRoot);
		Placement->NodeLabel = FText::FromString(Label);
		Placement->LinkedGraph = Child.Graph;
		Placement->RebuildOutcomePinsFromLinkedGraph();
		if (!TestTrue(TEXT("Enter each linked placement"), Wire(EntryOf(*ParentRoot), TEXT("Entered"), Placement, TEXT("Activate")))) return false;
	}
	FAssetRegistryModule::AssetCreated(Owner.Graph);
	FAssetRegistryModule::AssetCreated(Child.Graph);
	FAssetRegistryModule::AssetCreated(Parent.Graph);
	ON_SCOPE_EXIT
	{
		FAssetRegistryModule::AssetDeleted(Parent.Graph);
		FAssetRegistryModule::AssetDeleted(Child.Graph);
		FAssetRegistryModule::AssetDeleted(Owner.Graph);
	};

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Published owner and two placements of the same child"), Compiler.Compile(Owner.Graph)
		&& Compiler.Compile(Child.Graph) && Compiler.Compile(Parent.Graph))) return false;
	const auto OldNodes = Parent.Graph->GetCompiledNodes();
	Child.Graph->SetQuestlineID(OwnerID);
	AddExpectedError(TEXT("is already used"), EAutomationExpectedErrorFlags::Contains, 0);
	TestFalse(TEXT("The direct compile rejects the occupied identity"), Compiler.Compile(Child.Graph));
	TestFalse(TEXT("The parent also rejects the occupied identity"), Compiler.Compile(Parent.Graph));
	for (const auto& Pair : OldNodes)
		TestTrue(TEXT("The parent keeps its published nodes"), Parent.Graph->GetCompiledNodes().FindRef(Pair.Key) == Pair.Value);

	for (bool bOwnerFirst : {true, false})
	{
		const FQuestWorld Game;
		TStrongObjectPtr<UQuestCompileRewardObserver> OwnerXP(NewObject<UQuestCompileRewardObserver>());
		TStrongObjectPtr<UQuestCompileRewardObserver> ChildXP(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *OwnerXP, OwnerReward);
		ObserveXP(Game, *ChildXP, ChildReward);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, bOwnerFirst ? Owner.Graph : Parent.Graph);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, bOwnerFirst ? Parent.Graph : Owner.Graph);
		TestTrue(TEXT("The existing run completes"), Complete(Game, *Owner.Graph, TEXT("First"), Solved));
		TestEqual(TEXT("Only the owner's reward is granted for its completion"), OwnerXP->Grants, 1);
		TestEqual(TEXT("No reward from the linked graph yet"), ChildXP->Grants, 0);
		TestTrue(TEXT("The last working linked route completes"), Complete(Game, *Parent.Graph, TEXT("FirstPlacement.First"), Solved));
		TestEqual(TEXT("The first placement grants its own reward once"), ChildXP->Grants, 1);
		TestTrue(TEXT("The second placement completes independently"), Complete(Game, *Parent.Graph, TEXT("SecondPlacement.First"), Solved));
		TestEqual(TEXT("The second placement grants the shared set once for itself"), ChildXP->Grants, 2);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestDuplicatePublishedIdentity, "SimpleQuest.Compile.DuplicatePublishedIdentity",
	QuestCompilePublicationTests::Flags)
bool FQuestDuplicatePublishedIdentity::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString Dir = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/");
	QuestTestFixtures::FCompileFixture Original(*(Dir + TEXT("Original")));
	FAssetRegistryModule::AssetCreated(Original.Graph);
	ON_SCOPE_EXIT { FAssetRegistryModule::AssetDeleted(Original.Graph); };

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Publish the original"), StartFirst(*Original.Graph) && Compiler.Compile(Original.Graph))) return false;

	UPackage* Package = CreatePackage(*(Dir + TEXT("Copy")));
	auto* Copy = DuplicateObject<UQuestlineGraph>(Original.Graph, Package, TEXT("Copy"));
	Copy->SetQuestlineID(UniqueName());
	FAssetRegistryModule::AssetCreated(Copy);
	ON_SCOPE_EXIT { FAssetRegistryModule::AssetDeleted(Copy); };

	TestTrue(TEXT("An uncompiled copy has no published identity"), Copy->GetCompiledIdentityTag().IsNone());
	TestTrue(TEXT("The copy does not claim the original's identity"), Compiler.Compile(Original.Graph));

	const FQuestWorld Game;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Copy);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Original.Graph);
	return TestTrue(TEXT("Starting the unpublished copy does not block the original"), Game.IsActive(*Original.Graph, TEXT("First")));
}

// REQ-NARRATIVE-AUTHORING. v0.9.2 persisted the original identity on an otherwise uncompiled copy.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestLegacyCopyIdentity, "SimpleQuest.Compile.LegacyCopyDoesNotClaimPublishedID",
	QuestCompilePublicationTests::Flags)
bool FQuestLegacyCopyIdentity::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString Dir = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/");
	const FString OwnerName = UniqueName();
	QuestTestFixtures::FCompileFixture Owner(*(Dir + OwnerName));
	Owner.Graph->Rename(*OwnerName, Owner.Package, REN_DontCreateRedirectors | REN_DoNotDirty);
	FAssetRegistryModule::AssetCreated(Owner.Graph);
	ON_SCOPE_EXIT { FAssetRegistryModule::AssetDeleted(Owner.Graph); };
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Publish the original under its asset name"), StartFirst(*Owner.Graph) && Compiler.Compile(Owner.Graph)))
		return false;

	auto* Package = CreatePackage(*(Dir + TEXT("Copy")));
	auto* Copy = DuplicateObject<UQuestlineGraph>(Owner.Graph, Package, TEXT("Copy"));
	const auto* Identity = FindFProperty<FNameProperty>(UQuestlineGraph::StaticClass(), TEXT("CompiledIdentityTag"));
	if (!TestTrue(TEXT("Set up the exact v0.9.2 copy shape"), Identity && Copy->GetCompiledQuestTags().IsEmpty()
		&& Copy->GetCompiledNodes().IsEmpty() && Copy->GetEffectiveID() != Owner.Graph->GetEffectiveID())) return false;
	const FName OwnerID = Owner.Graph->GetCompiledIdentityTag();
	Identity->SetPropertyValue_InContainer(Copy, OwnerID);

	const FString Filename = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	ON_SCOPE_EXIT
	{
		ResetLoaders(Package);
		FAssetRegistryModule::PackageDeleted(Package);
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};
	const FSoftObjectPath CopyPath(Copy);
	FAssetRegistryModule::AssetCreated(Copy);
	FSavePackageArgs Args;
	Args.SaveFlags = SAVE_NoError;
	if (!TestTrue(TEXT("Save the legacy copy without compiling it"), UPackage::SavePackage(Package, Copy, *Filename, Args))) return false;
	auto& Registry = FAssetRegistryModule::GetRegistry();
	Registry.ScanFilesSynchronous({ FPaths::ConvertRelativePathToFull(Filename) }, true);
	const auto DiskCopy = Registry.GetAssetByObjectPath(CopyPath, true);
	if (!TestTrue(TEXT("Saved metadata reproduces the original ID without a published tag list"),
		DiskCopy.IsValid() && DiskCopy.GetTagValueRef<FName>(TEXT("CompiledIdentityTag")) == OwnerID
		&& DiskCopy.GetTagValueRef<FString>(TEXT("CompiledQuestTags")).IsEmpty())) return false;

	TestTrue(TEXT("The loaded legacy copy cannot reserve the original's ID"), Compiler.Compile(Owner.Graph));
	{
		const FQuestWorld Game;
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Copy);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Owner.Graph);
		TestTrue(TEXT("Starting the legacy copy cannot take over the original run"), Game.IsActive(*Owner.Graph, TEXT("First")));
	}

	if (!TestTrue(TEXT("Leave only the saved registry record for the old copy"),
		Copy->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty)
		&& CopyPath.ResolveObject() == nullptr && Registry.GetAssetByObjectPath(CopyPath, true).IsValid())) return false;
	TestTrue(TEXT("The original can publish with the old copy present only on disk"), Compiler.Compile(Owner.Graph));

	QuestTestFixtures::FCompileFixture Parent(*(Dir + TEXT("Parent")));
	Parent.Graph->SetQuestlineID(UniqueName());
	auto* Linked = AddNode<UQuestlineNode_LinkedQuestline>(*Parent.Graph->QuestlineEdGraph);
	Linked->NodeLabel = FText::FromString(TEXT("Placement"));
	Linked->LinkedGraph = Owner.Graph;
	Linked->RebuildOutcomePinsFromLinkedGraph();
	if (!TestTrue(TEXT("Connect the original through a linked placement"),
		Wire(EntryOf(*Parent.Graph->QuestlineEdGraph), TEXT("Entered"), Linked, TEXT("Activate")))) return false;
	return TestTrue(TEXT("The parent can also embed the actual owner"), Compiler.Compile(Parent.Graph));
}

// REQ-NARRATIVE-AUTHORING. The saved parent keeps its embedded identity until republished.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSavedPlacementOwnsID, "SimpleQuest.Compile.SavedPlacementReservesIdentity",
	QuestCompilePublicationTests::Flags)
bool FQuestSavedPlacementOwnsID::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString Dir = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/");
	QuestTestFixtures::FCompileFixture Child(*(Dir + TEXT("Child")));
	QuestTestFixtures::FCompileFixture Parent(*(Dir + TEXT("Parent")));
	QuestTestFixtures::FCompileFixture Applicant(*(Dir + TEXT("Applicant")));
	const FString OldID = UniqueName();
	Child.Graph->SetQuestlineID(OldID);
	TArray<UQuestlineNode_Step*> ChildSteps;
	Child.Graph->QuestlineEdGraph->GetNodesOfClass(ChildSteps);
	for (auto* Step : ChildSteps) Step->DisplayData = nullptr;
	Parent.Graph->SetQuestlineID(UniqueName());
	Applicant.Graph->SetQuestlineID(UniqueName());
	auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(*Parent.Graph->QuestlineEdGraph);
	Placement->NodeLabel = FText::FromString(TEXT("Placement"));
	Placement->LinkedGraph = Child.Graph;
	Placement->RebuildOutcomePinsFromLinkedGraph();
	const FString Filename = FPackageName::LongPackageNameToFilename(Parent.Package->GetName(),
		FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	FAssetRegistryModule::AssetCreated(Parent.Graph);
	FAssetRegistryModule::AssetCreated(Child.Graph);
	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	ON_SCOPE_EXIT
	{
		Editors->CloseAllEditorsForAsset(Parent.Graph);
		FAssetRegistryModule::AssetDeleted(Child.Graph);
		ResetLoaders(Parent.Package);
		FAssetRegistryModule::PackageDeleted(Parent.Package);
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Save the old placement from the editor"), Editors->OpenEditorForAsset(Parent.Graph)
		&& SaveThroughEditor(*Editors, *Parent.Graph) && FPaths::FileExists(Filename))) return false;
	Child.Graph->SetQuestlineID(UniqueName());
	if (!TestTrue(TEXT("The child can publish under a new ID"), Compiler.Compile(Child.Graph))) return false;
	Applicant.Graph->SetQuestlineID(OldID);
	AddExpectedError(TEXT("is already used"), EAutomationExpectedErrorFlags::Contains, 0);
	TestFalse(TEXT("Another asset cannot steal the ID of the saved placement"), Compiler.Compile(Applicant.Graph));
	if (!TestTrue(TEXT("Republish and save the parent"), SaveThroughEditor(*Editors, *Parent.Graph))) return false;
	TestTrue(TEXT("The retired ID is usable after its last placement is saved"), Compiler.Compile(Applicant.Graph));
	return true;
}

// REQ-NARRATIVE-AUTHORING. A completion crossing a utility node is still the same completion.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompileOverlappingForwardExit, "SimpleQuest.Compile.RefusesOverlappingForwardExit",
	QuestCompilePublicationTests::Flags)
bool FQuestCompileOverlappingForwardExit::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	UEdGraph* Root = Fixture.Graph->QuestlineEdGraph;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Step = StartFirst(*Fixture.Graph);
	auto* DirectExit = AddNode<UQuestlineNode_Exit>(*Root);
	auto* ForwardExit = AddNode<UQuestlineNode_Exit>(*Root);
	auto* AddFact = AddNode<UQuestlineNode_AddFact>(*Root);
	DirectExit->OutcomeTag = ForwardExit->OutcomeTag = Solved;
	if (!Step) return false;
	Step->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	Step->RefreshOutcomePins();
	auto* Specific = Step->FindPin(Solved.GetTagName(), EGPD_Output);
	if (!TestNotNull(TEXT("The objective exposes the named Solved output"), Specific)) return false;
	if (!TestTrue(TEXT("Different exit nodes use the same authored outcome"),
		Wire(Step, TEXT("Any Outcome"), DirectExit, TEXT("Outcome")) &&
		Wire(Step, Solved.GetTagName(), AddFact, TEXT("Enter")) &&
		Wire(AddFact, TEXT("Forward"), ForwardExit, TEXT("Outcome")))) return false;

	const FGuid Reward = AddXP(*Fixture.Graph, Solved, 5);
	FQuestlineGraphCompiler Compiler;
	AddExpectedError(TEXT("reaches a questline end node"), EAutomationExpectedErrorFlags::Contains, 0);
	for (int32 Attempt = 0; Attempt != 2; ++Attempt)
	{
		TestFalse(TEXT("The overlapping routes must be rejected before publication"), Compiler.Compile(Fixture.Graph));
		TestTrue(TEXT("A failed first compile never publishes its ID"), Fixture.Graph->GetCompiledIdentityTag().IsNone());
	}

	auto* Any = Step->FindPinChecked(TEXT("Any Outcome"));
	Specific->BreakAllPinLinks();
	if (!TestTrue(TEXT("Add the second completion route to the same output"),
		Wire(Step, TEXT("Any Outcome"), AddFact, TEXT("Enter")))) return false;
	TestFalse(TEXT("One output still cannot resolve the questline twice"), Compiler.Compile(Fixture.Graph));
	Any->BreakAllPinLinks();
	if (!Wire(Step, Solved.GetTagName(), AddFact, TEXT("Enter"))) return false;
	for (bool bThroughForward : {true, false})
	{
		if (!bThroughForward)
		{
			Specific->BreakAllPinLinks();
			if (!Wire(Step, TEXT("Any Outcome"), DirectExit, TEXT("Outcome"))) return false;
		}
		if (!TestTrue(TEXT("Either route compiles on its own"), Compiler.Compile(Fixture.Graph))) return false;
		const FQuestWorld Game;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, Reward);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		TestTrue(TEXT("Complete the active objective"), Complete(Game, *Fixture.Graph, TEXT("First"), Solved));
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		const auto* Record = State->GetQuestResolution(Fixture.Graph->GetIdentityTag());
		TestTrue(TEXT("One completion under the questline identity"), Record && Record->GetCount() == 1);
		TestEqual(TEXT("One reward for one completion"), Observer->Grants, 1);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestEndAfterRecompile, "SimpleQuest.Compile.EndRunAfterRecompile",
	QuestCompilePublicationTests::Flags)
bool FQuestEndAfterRecompile::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture A(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture B(*(TEXT("/Temp/") + UniqueName()));
	A.Graph->SetQuestlineID(UniqueName());
	B.Graph->SetQuestlineID(UniqueName());
	SetReplay(*A.Graph, true);
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Two independent quests have playable entries"), StartFirst(*A.Graph) && StartFirst(*B.Graph)
		&& Compiler.Compile(A.Graph) && Compiler.Compile(B.Graph))) return false;
	const FQuestWorld Game;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, A.Graph);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, B.Graph);
	if (!TestTrue(TEXT("Both objectives are active"), Game.IsActive(*A.Graph, TEXT("First")) && Game.IsActive(*B.Graph, TEXT("First")))) return false;
	const FSimpleQuestSaveSnapshot Snapshot = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
	TArray<UQuestlineNode_Step*> Steps;
	A.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	EntryOf(*A.Graph->QuestlineEdGraph)->FindPinChecked(TEXT("Entered"))->BreakAllPinLinks();
	if (!TestTrue(TEXT("Recompile the asset with a different entry"),
		Steps.Num() == 2 && Wire(EntryOf(*A.Graph->QuestlineEdGraph), TEXT("Entered"), Steps[1], TEXT("Activate"))
		&& Compiler.Compile(A.Graph))) return false;
	USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, A.Graph);
	TestFalse(TEXT("End releases the objective held by the current game instance"), Game.IsActive(*A.Graph, TEXT("First")));
	TestTrue(TEXT("The other quest is still playing"), Game.IsActive(*B.Graph, TEXT("First")));
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, A.Graph);
	TestTrue(TEXT("Replay in the same game instance uses its published entry"), Game.IsActive(*A.Graph, TEXT("First")));
	TestFalse(TEXT("Replay does not start the entry of the recompiled asset"), Game.IsActive(*A.Graph, TEXT("Second")));
	USimpleQuestBlueprintLibrary::RestoreQuestState(Game.World, Snapshot);
	return TestTrue(TEXT("Restore uses the registered instance after recompile"), Game.IsActive(*A.Graph, TEXT("First")));
}

namespace QuestCompilePublicationTests
{
	class FFilteringCompiler : public FQuestlineGraphCompiler
	{
	public:
		explicit FFilteringCompiler(UQuestlineGraph& InAsset) : Asset(InAsset) {}
		UQuestlineGraph& Asset;
		bool bReceivedAsset = false;

	protected:
		void RegisterCompiledTags(UQuestlineGraph* Graph) override
		{
			bReceivedAsset = Graph == &Asset && !Graph->HasAnyFlags(RF_Transient) && Graph->QuestlineEdGraph != nullptr;
			FQuestlineGraphCompiler::RegisterCompiledTags(Graph);
		}

		void ResolvePinToTags(UEdGraphPin* Pin, const FString& Prefix,
			const TMap<FName, TArray<FQuestBoundaryCompletion>>& Boundaries, TArray<FString>& Visited,
			TArray<FName>& Tags, TArray<FQuestBoundaryCompletion>& Completions,
			TMap<FName, TArray<TWeakObjectPtr<const UEdGraphNode>>>* Exits,
			TArray<FQuestGraphResolution>* Resolutions, TArray<FName>* Deactivations) override
		{
			FQuestlineGraphCompiler::ResolvePinToTags(Pin, Prefix, Boundaries, Visited, Tags, Completions, Exits, Resolutions, Deactivations);
			if (Resolutions) Resolutions->RemoveAll([](const auto& Exit)
			{
				return Exit.OutcomeTag.GetTagName() == TEXT("SimpleQuest.Outcome.Solved");
			});
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompilerHooks, "SimpleQuest.Compile.PreservesCompilerHooks",
	QuestCompilePublicationTests::Flags)
bool FQuestCompilerHooks::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Fixture.Graph->QuestlineEdGraph);
	Exit->OutcomeTag = Solved;
	if (!TestTrue(TEXT("There is a completion for the override to filter"),
		Wire(StartFirst(*Fixture.Graph), TEXT("Any Outcome"), Exit, TEXT("Outcome")))) return false;
	const FGuid Reward = AddXP(*Fixture.Graph, Solved, 5);
	FFilteringCompiler Compiler(*Fixture.Graph);
	for (int32 Attempt = 0; Attempt != 2; ++Attempt)
	{
		if (!TestTrue(TEXT("Compile with the public extension"), Compiler.Compile(Fixture.Graph))) return false;
		TestTrue(TEXT("The registrar receives the original asset"), Compiler.bReceivedAsset);
		const FQuestWorld Game;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, Reward);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		TestTrue(TEXT("The objective completes through the public API"), Complete(Game, *Fixture.Graph, TEXT("First"), Solved));
		TestEqual(TEXT("The filtered Exit never rewards on the first or subsequent compile"), Observer->Grants, 0);
	}
	return true;
}


// REQ-NARRATIVE-AUTHORING. Failure after Rename preflight leaves the previous quest and rewards playable.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompileMoveFailure, "SimpleQuest.Compile.FailedMovePreservesPublication",
	QuestCompilePublicationTests::Flags)
bool FQuestCompileMoveFailure::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto* Step = StartFirst(*Fixture.Graph);
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Fixture.Graph->QuestlineEdGraph);
	Exit->OutcomeTag = Solved;
	if (!Wire(Step, TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
	const FGuid Reward = AddXP(*Fixture.Graph, Solved, 10);
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Publish the first graph"), Compiler.Compile(Fixture.Graph))) return false;
	const auto Previous = Fixture.Graph->GetCompiledNodes();
	const auto Tags = Fixture.Graph->GetCompiledQuestTags();
	Fixture.Graph->QuestlineRewards.FindChecked(Solved).Rewards = {NewObject<UQuestCompileUnmovableReward>(Fixture.Graph)};
	Step->NodeLabel = FText::FromString(TEXT("Replacement"));
	const FName NewTag(Fixture.Graph->GetCompiledIdentityTag().ToString() + TEXT(".Replacement"));

	AddExpectedError(TEXT("cannot move compiled subobject"), EAutomationExpectedErrorFlags::Contains, 0);
	TestFalse(TEXT("An export that cannot move makes publication fail"), Compiler.Compile(Fixture.Graph));
	TestEqual(TEXT("The previous published tag list remains"), Fixture.Graph->GetCompiledQuestTags(), Tags);
	TestFalse(TEXT("The candidate is not left in the tag registry"), FGameplayTag::RequestGameplayTag(NewTag, false).IsValid());
	for (const auto& Pair : Previous)
	{
		const auto* Retained = Fixture.Graph->GetCompiledNodes().FindRef(Pair.Key).Get();
		TestTrue(TEXT("The original export is still stored in the original asset"), Retained && Retained == Pair.Value
			&& Retained->GetOuter() == Fixture.Graph);
	}

	const FQuestWorld Game;
	TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
	ObserveXP(Game, *Observer, Reward);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
	TestTrue(TEXT("The previously published objective can complete"), Complete(Game, *Fixture.Graph, TEXT("First"), Solved));
	return TestEqual(TEXT("It still grants the originally published reward"), Observer->Grants, 1);
}

#endif

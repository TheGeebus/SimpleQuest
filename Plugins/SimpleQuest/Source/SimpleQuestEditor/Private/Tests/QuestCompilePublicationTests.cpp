// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetRegistryModule.h"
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
#include "Nodes/QuestlineNode_Quest.h"
#include "Quests/QuestNodeBase.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Tests/QuestGraphFixture.h"
#include "Toolkit/QuestlineGraphEditor.h"
#include "UObject/Linker.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/StrongObjectPtr.h"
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
			FName(FString::Printf(TEXT("SimpleQuest.Questline.%s.%s"), *Graph.GetQuestlineID(), Label)), false);
	}

	bool IsStepActive(UQuestlineGraph& Graph, const TCHAR* Expected, const TCHAR* Other)
	{
		TStrongObjectPtr<UGameInstance> Instance(NewObject<UGameInstance>(GEngine));
		Instance->InitializeStandalone();
		UWorld* World = Instance->GetWorld();
		if (!World) return false;

		ON_SCOPE_EXIT
		{
			Instance->Shutdown();
			GEngine->DestroyWorldContext(World);
			World->DestroyWorld(false);
		};

		USimpleQuestBlueprintLibrary::StartQuestline(World, &Graph);
		return USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(World, StepTag(Graph, Expected))
			&& !USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(World, StepTag(Graph, Other));
	}

	bool SaveThroughEditor(UAssetEditorSubsystem& Editors, UQuestlineGraph& Graph)
	{
		IAssetEditorInstance* Instance = Editors.FindEditorForAsset(&Graph, false);
		const auto Save = FInputBindingManager::Get().FindCommandInContext(TEXT("AssetEditor"), TEXT("SaveAsset"));
		TGuardValue<bool> ScriptSave(GIsRunningUnattendedScript, true);
		return Instance && Save && static_cast<FQuestlineGraphEditor*>(Instance)->GetToolkitCommands()->TryExecuteAction(Save.ToSharedRef());
	}
}

// REQ-NARRATIVE-AUTHORING. The saved draft and the last runnable version must survive an invalid Objective.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompilePreservesPublication, "SimpleQuest.Compile.FailedSavePreservesPublication",
	QuestCompilePublicationTests::Flags)
bool FQuestCompilePreservesPublication::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString PackageName = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/QL_CompileFixture");
	QuestTestFixtures::FCompileFixture Fixture(*PackageName);
	Fixture.Graph->SetQuestlineID(UniqueName());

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
		TestTrue(TEXT("First still activates when the saved draft is run"), IsStepActive(*Reopened, TEXT("First"), TEXT("Second")));
	}

	Steps[1]->ObjectiveClass = UCountingQuestObjective::StaticClass();
	Entered->BreakLinkTo(FirstIn);
	if (!TestTrue(TEXT("Change the entry route to Second"), EdGraph->GetSchema()->TryCreateConnection(Entered, SecondIn))) return false;
	FQuestlineGraphCompiler Compiler;
	TestTrue(TEXT("Repair publishes the new route"), Compiler.Compile(Fixture.Graph)
		&& IsStepActive(*Fixture.Graph, TEXT("Second"), TEXT("First")));
	TestTrue(TEXT("Successful compile clears the last error"), Fixture.Graph->LastCompileErrors.IsEmpty());
	return true;
}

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

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the original quest"), Compiler.Compile(Fixture.Graph))) return false;
	const uint32 SuccessfulHash = Fixture.Graph->GetCompiledSourceHash();
	const auto OldNodes = Fixture.Graph->GetCompiledNodes();
	const auto OldTags = Fixture.Graph->GetCompiledQuestTags();

	// Like the source importer, add the second wire directly so the late compiler check sees both paths.
	Solved->MakeLinkTo(Exit);
	Quest->NodeLabel = FText::FromString(TEXT("RenamedQuest"));
	AddExpectedError(TEXT("reaches a questline end node"), EAutomationExpectedErrorFlags::Contains, 1);
	TestFalse(TEXT("Overlapping exit routes fail at the end of compilation"), Compiler.Compile(Fixture.Graph));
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

#endif

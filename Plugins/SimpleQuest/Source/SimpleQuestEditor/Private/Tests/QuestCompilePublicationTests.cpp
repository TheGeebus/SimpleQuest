// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Resolver/Verification/QuestCompiledModelDump.h"
#include "Resolver/QuestGraphStaging.h"
#include "Objectives/Examples/InteractAllTargetsObjective.h"
#include "Misc/EngineVersionComparison.h"
#include "UObject/UObjectHash.h"
#include "Debug/QuestPIEDebugChannel.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Utilities/QuestPublicationFiles.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "Tests/QuestPlacementFixture.h"
#include "QuestRuntimeFixture.h"
#include "Components/QuestGiverComponent.h"
#include "Components/QuestObserverComponent.h"
#include "Components/QuestTriggerComponent.h"
#include "BlueprintAsync/QuestLifecycleObserver.h"
#include "Quests/QuestPrereqRuleNode.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Events/QuestClearBlockRequestEvent.h"
#include "Components/QuestRewardRecipientComponent.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphNode_Comment.h"
#include "Events/QuestActivationGroupTriggeredEvent.h"
#include "Events/QuestGivenEvent.h"
#include "Events/QuestUnblockedEvent.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Framework/Commands/InputBindingManager.h"
#include "Framework/Commands/UICommandList.h"
#include "GameFramework/SaveGame.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "GameplayTagsSettings.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopedCVar.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupEntry.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupExit.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/Utility/QuestlineNode_AddFact.h"
#include "Nodes/Utility/QuestlineNode_PrereqGate.h"
#include "Nodes/Utility/QuestlineNode_Reward.h"
#include "Nodes/Utility/QuestlineNode_SetBlocked.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteFactTag.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteNot.h"
#include "PackageTools.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/QuestStep.h"
#include "Quests/Quest.h"
#include "Quests/QuestRewardNode.h"
#include "Quests/Types/QuestAdvancementHold.h"
#include "Quests/Types/QuestResolutionRecord.h"
#include "Rewards/XPReward.h"
#include "Rewards/Modifiers/ClampAmountModifier.h"
#include "Rewards/Modifiers/RequireFactModifier.h"
#include "Rewards/Modifiers/ScaleAmountModifier.h"
#include "Rewards/RewardSetDataAsset.h"
#include "Resolver/JsonQuestDataFormat.h"
#include "Resolver/QuestDataBundle.h"
#include "Resolver/QuestInPlacePlan.h"
#include "Resolver/TsvQuestDataFormat.h"
#include "ScopedTransaction.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "SimpleQuestEditor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Events/QuestTriggerDeactivatedEvent.h"
#include "Components/SimpleCoreObserverComponent.h"
#include "Resolver/QuestImportOperations.h"
#include "Events/QuestTriggerFiredEvent.h"
#include "Events/QuestTriggerResponseEvent.h"
#include "Events/QuestProgressRefusedEvent.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Tests/QuestCompileRewardObserver.h"
#include "Tests/QuestOperationTestObjects.h"
#include "Tests/QuestGraphFixture.h"
#include "TimerManager.h"
#include "Toolkit/QuestlineGraphEditor.h"
#include "UObject/Linker.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "Utilities/QuestlineGraphCompiler.h"
#include "Utilities/QuestTagComposer.h"
#include "Utilities/ScopedFixtureGameplayTags.h"
#include "Utilities/SimpleQuestEditorUtils.h"

#include "Tests/QuestPublicationTestSupport.h"
namespace QuestCompilePublicationTests
{
	class FFilteringCompiler : public FQuestlineGraphCompiler
	{
	public:
		explicit FFilteringCompiler(UQuestlineGraph& InAsset) : Asset(InAsset) {}
		UQuestlineGraph& Asset;
		bool bReceivedAsset = false;
		bool bCoherent = false;
		int32 Registrations = 0;
		bool bAlreadyPublished = false;

	protected:
		void RegisterCompiledTags(UQuestlineGraph* Graph) override
		{
			++Registrations;
			const FName Root = Graph->GetCompiledIdentityTag();
			bCoherent = !Graph->GetCompiledNodes().IsEmpty() && !Root.IsNone() && Graph->GetCompiledQuestTags().Contains(Root);
			if (Registrations == 1) bAlreadyPublished = FGameplayTag::RequestGameplayTag(Root, false).IsValid();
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


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompileKeepsCanonicalOwner, "SimpleQuest.Compile.KeepsCanonicalTagOwner",
	QuestCompilePublicationTests::Flags)
bool FQuestCompileKeepsCanonicalOwner::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString ID = UniqueName();
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Game/SimpleQuestAutomation/") + ID + TEXT("/QL_TagOwner")));
	Fixture.Graph->SetQuestlineID(ID);
	TArray<UQuestlineNode_Step*> Steps;
	Fixture.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	auto* Owner = Steps[0];
	auto* Other = Steps[1];
	Owner->QuestGuid = FGuid::NewGuid();
	Other->QuestGuid = FGuid::NewGuid();
	Owner->NodeLabel = FText::FromString(TEXT("Find Cat"));
	const FText OtherName = Other->NodeLabel;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	const FGameplayTag Original = StepTag(*Fixture.Graph, TEXT("Find_Cat"));
	const FName OldName = Original.GetTagName();
	const UQuestNodeBase* Published = Fixture.Graph->GetCompiledNodes().FindRef(OldName);
	if (!TestNotNull(TEXT("The exported tag belongs to the first Step"), Published)) return false;
	ON_SCOPE_EXIT { FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({OldName}); };

	TArray<uint8> UnloadedReference;
	{
		FMemoryWriter Writer(UnloadedReference, true);
		FObjectAndNameAsStringProxyArchive Archive(Writer, false);
		FGameplayTag Copy = Original;
		FGameplayTag::StaticStruct()->SerializeItem(Archive, &Copy, nullptr);
	}
	Owner->NodeLabel = FText::FromString(TEXT("Search"));
	FText Reason;
	TestFalse(TEXT("A canonicalised label cannot take the other Step's last compiled name"),
		Other->IsLabelAvailable(TEXT("find cat"), Reason));
	Other->NodeLabel = FText::FromString(TEXT("Find Cat"));
	AddExpectedMessagePlain(FString::Printf(TEXT("Cannot publish '%s': its canonical tag"), *OldName.ToString()),
		EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("Compiler independently refuses a batch with the old tag assigned to the wrong node"), Compiler.Compile(Fixture.Graph));
	TestTrue(TEXT("A rejected compile preserves the published owner"), Fixture.Graph->GetCompiledNodes().FindRef(OldName).Get() == Published);
	TestTrue(TEXT("The rejected compile reports no renames"), Compiler.GetDetectedRenames().IsEmpty());

	Other->NodeLabel = OtherName;
	if (!TestTrue(TEXT("The legitimate rename can still be compiled"), Compiler.Compile(Fixture.Graph))) return false;
	const FGameplayTag Renamed = StepTag(*Fixture.Graph, TEXT("Search"));
	const auto* NewOwner = Fixture.Graph->GetCompiledNodes().FindRef(Renamed.GetTagName()).Get();
	TestTrue(TEXT("The new canonical tag belongs to the same authored Step"), NewOwner && NewOwner->GetAuthoredNodeGuid() == Owner->QuestGuid);
	TestFalse(TEXT("The historical name stays reserved after publishing the rename"), Other->IsLabelAvailable(TEXT("Find Cat"), Reason));
	FGameplayTag Reloaded;
	FMemoryReader Reader(UnloadedReference, true);
	FObjectAndNameAsStringProxyArchive Archive(Reader, false);
	FGameplayTag::StaticStruct()->SerializeItem(Archive, &Reloaded, nullptr);
	return TestEqual(TEXT("A persisted reference resolves to the original owner's new tag"), Reloaded, Renamed);
}

class FQuestCompilePreservesPublication : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Parameters);
};

bool FQuestCompilePreservesPublication::RunVariant(const FString& Parameters)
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

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCompilePreservesPublication_ReplayDisabledDraftEnabled, FQuestCompilePreservesPublication, "SimpleQuest.Compile.FailedSavePreservesPublication.ReplayDisabledDraftEnabled", QuestCompilePublicationTests::Flags)
bool FQuestCompilePreservesPublication_ReplayDisabledDraftEnabled::RunTest(const FString&)
{
	return RunVariant(TEXT("InitiallyDisabled"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCompilePreservesPublication_ReplayEnabledDraftDisabled, FQuestCompilePreservesPublication, "SimpleQuest.Compile.FailedSavePreservesPublication.ReplayEnabledDraftDisabled", QuestCompilePublicationTests::Flags)
bool FQuestCompilePreservesPublication_ReplayEnabledDraftDisabled::RunTest(const FString&)
{
	return RunVariant(TEXT("InitiallyEnabled"));
}

class FQuestPublishRetriesDiskFailures : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestPublishRetriesDiskFailures::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const FString PackageName = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/QL_SaveProbe");
	auto Fixture = MakeShared<QuestTestFixtures::FCompileFixture>(*PackageName);
	auto* Graph = Fixture->Graph;
	Graph->SetQuestlineID(UniqueName());
	auto* Step = StartFirst(*Graph);
	if (!Step) return false;
	Step->QuestGuid = FGuid::NewGuid();

	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	FAssetRegistryModule::AssetCreated(Graph);
	if (!TestTrue(TEXT("Save the working package"), Editors->OpenEditorForAsset(Graph)
		&& SaveThroughEditor(*Editors, *Graph) && FPaths::FileExists(Filename))) return false;

	const FName Old = StepTag(*Graph, TEXT("First")).GetTagName();
	const FName New(*(Graph->GetCompiledIdentityTag().ToString() + TEXT(".AfterRetry")));
	const auto HasRedirect = [Old, New]
	{
		return GetDefault<UGameplayTagsSettings>()->GameplayTagRedirects.ContainsByPredicate([Old, New](const FGameplayTagRedirect& Redirect)
		{
			return Redirect.OldTagName == Old && Redirect.NewTagName == New;
		});
	};
	const FString Generated = QuestPublication::ConfigDir() / TEXT("SimpleQuest/SimpleQuestCompiledTags.ini");
	const FString RedirectIni = QuestPublication::ConfigDir() / TEXT("DefaultGameplayTags.ini");
	const bool bPackage = Scenario == TEXT("Package");
	TUniquePtr<IFileHandle> Lock(FPlatformFileManager::Get().GetPlatformFile().OpenRead(*(bPackage ? Filename : RedirectIni), false));
	if (!TestTrue(TEXT("Hold the target file without write sharing"), Lock.IsValid())) return false;

	if (bPackage)
	{
		AddExpectedError(TEXT("Error moving file"), EAutomationExpectedErrorFlags::Contains, 0);
		AddExpectedError(TEXT("Failed to move"), EAutomationExpectedErrorFlags::Contains, 0);
		AddExpectedError(TEXT("Error saving"), EAutomationExpectedErrorFlags::Contains, 0);
	}
	else
	{
		AddExpectedMessagePlain(TEXT("failed to write"), EAutomationExpectedMessageFlags::Contains, 0);
	}
	TArray<uint8> Before, DuringLock;
	if (!FFileHelper::LoadFileToArray(Before, *Filename)) return false;
	Step->NodeLabel = FText::FromString(TEXT("AfterRetry"));
	Graph->MarkPackageDirty();
	SaveThroughEditor(*Editors, *Graph);
	FFileHelper::LoadFileToArray(DuringLock, *Filename);
	TestEqual(TEXT("Only a successful package write changes disk bytes"), Before == DuringLock, bPackage);
	if (bPackage)
	{
		FString Tags;
		TestTrue(TEXT("The old package still owns the persisted tags"),
			FFileHelper::LoadFileToString(Tags, *Generated) && Tags.Contains(Old.ToString()) && !Tags.Contains(New.ToString()));
		TestTrue(TEXT("The old tag still resolves for the published package"), FGameplayTag::RequestGameplayTag(Old, false).IsValid());
	}

	ADD_LATENT_AUTOMATION_COMMAND(FDelayedFunctionLatentCommand(
		[this, HasRedirect, Guard = MakeShared<TUniquePtr<IFileHandle>>(MoveTemp(Lock))]
		{
			TestFalse(TEXT("A failed write does not publish a redirect"), HasRedirect());
			Guard->Reset();
		}, 0.2f));
	ADD_LATENT_AUTOMATION_COMMAND(FDelayedFunctionLatentCommand([this, Fixture, Editors, Filename, Scenario, bPackage]
	{
		if (bPackage)
		{
			TestTrue(TEXT("Retry the ordinary editor Save command"), SaveThroughEditor(*Editors, *Fixture->Graph));
		}
		else if (Scenario == TEXT("RedirectIniThenApply"))
		{
			int32 Compiled = 0;
			TestTrue(TEXT("Retry through the normal Apply compile batch"),
				ISimpleQuestEditorModule::Get().CompileQuestlineAndNeighborhood(Fixture->Graph, Compiled) && Compiled > 0);
		}
		else
		{
			FSavePackageArgs Args;
			Args.SaveFlags = SAVE_NoError;
			TestTrue(TEXT("Retry through the normal package writer"), UPackage::SavePackage(Fixture->Package, Fixture->Graph, *Filename, Args));
		}
	}, 0.2f));
	ADD_LATENT_AUTOMATION_COMMAND(FDelayedFunctionLatentCommand([this, Fixture, Editors, Filename, HasRedirect, Old]
	{
		TestTrue(TEXT("The successful retry publishes the original redirect"), HasRedirect());
		FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({Old});
		Editors->CloseAllEditorsForAsset(Fixture->Graph);
		ResetLoaders(Fixture->Package);
		FAssetRegistryModule::PackageDeleted(Fixture->Package);
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	}, 0.2f));
	return true;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestPublishRetriesDiskFailures_Package, FQuestPublishRetriesDiskFailures, "SimpleQuest.Compile.PublicationRetriesDiskFailures.Package", QuestCompilePublicationTests::Flags)
bool FQuestPublishRetriesDiskFailures_Package::RunTest(const FString&)
{
	return RunVariant(TEXT("Package"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestPublishRetriesDiskFailures_RedirectIni, FQuestPublishRetriesDiskFailures, "SimpleQuest.Compile.PublicationRetriesDiskFailures.RedirectIni", QuestCompilePublicationTests::Flags)
bool FQuestPublishRetriesDiskFailures_RedirectIni::RunTest(const FString&)
{
	return RunVariant(TEXT("RedirectIni"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestPublishRetriesDiskFailures_RedirectIniThenApply, FQuestPublishRetriesDiskFailures, "SimpleQuest.Compile.PublicationRetriesDiskFailures.RedirectIniThenApply", QuestCompilePublicationTests::Flags)
bool FQuestPublishRetriesDiskFailures_RedirectIniThenApply::RunTest(const FString&)
{
	return RunVariant(TEXT("RedirectIniThenApply"));
}

class FQuestLinkedNeighborSave : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestLinkedNeighborSave::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const bool bCompileChild = Scenario == TEXT("ThenCompileChild");
	const FString Folder = TEXT("/Game/SimpleQuestAutomation/") + UniqueName();
	auto Child = MakeShared<QuestTestFixtures::FCompileFixture>(*(Folder / TEXT("Child")));
	auto Parent = MakeShared<QuestTestFixtures::FCompileFixture>(*(Folder / TEXT("Parent")));
	Child->Graph->SetQuestlineID(UniqueName());
	Parent->Graph->SetQuestlineID(UniqueName());
	TArray<UQuestlineNode_Step*> ChildSteps;
	Child->Graph->QuestlineEdGraph->GetNodesOfClass(ChildSteps);
	for (auto* ChildStep : ChildSteps) ChildStep->DisplayData = nullptr;
	auto* Step = StartFirst(*Child->Graph);
	if (!TestNotNull(TEXT("The linked child has a playable entry"), Step)) return false;
	Step->QuestGuid = FGuid::NewGuid();
	auto& ParentRoot = *Parent->Graph->QuestlineEdGraph;
	auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(ParentRoot);
	Placement->LinkedGraph = Child->Graph;
	Placement->RebuildOutcomePinsFromLinkedGraph();
	if (!TestTrue(TEXT("Link the parent to the child"), Wire(EntryOf(ParentRoot), TEXT("Entered"), Placement, TEXT("Activate")))) return false;

	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	TArray<FString> Filenames;
	for (const auto& Fixture : {Child, Parent})
	{
		const FString Filename = FPackageName::LongPackageNameToFilename(Fixture->Package->GetName(), FPackageName::GetAssetPackageExtension());
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
		FAssetRegistryModule::AssetCreated(Fixture->Graph);
		if (!TestTrue(TEXT("Save each asset through its editor"), Editors->OpenEditorForAsset(Fixture->Graph)
			&& SaveThroughEditor(*Editors, *Fixture->Graph) && FPaths::FileExists(Filename))) return false;
		Filenames.Add(Filename);
	}
	FAssetRegistryModule::GetRegistry().ScanFilesSynchronous(Filenames, true);
	const FName Old = StepTag(*Child->Graph, TEXT("First")).GetTagName();
	const FName New(*(Child->Graph->GetCompiledIdentityTag().ToString() + TEXT(".UnsavedChild")));
	TArray<uint8> Previous;
	if (!FFileHelper::LoadFileToArray(Previous, *Filenames[0])) return false;
	if (!bCompileChild)
	{
		Step->NodeLabel = FText::FromString(TEXT("UnsavedChild"));
		Child->Graph->MarkPackageDirty();
	}
	TestTrue(TEXT("Save only the parent"), SaveThroughEditor(*Editors, *Parent->Graph));
	if (!bCompileChild)
		TestTrue(TEXT("The linked neighbor was recompiled in memory"), Child->Graph->GetCompiledQuestTags().Contains(New));

	ADD_LATENT_AUTOMATION_COMMAND(FDelayedFunctionLatentCommand([this, Child, Previous, Filenames, Old, New, Editors, Step, bCompileChild]
	{
		TArray<uint8> OnDisk;
		TestTrue(TEXT("Saving the parent did not write the child's package"), FFileHelper::LoadFileToArray(OnDisk, *Filenames[0]) && OnDisk == Previous);
		FString Tags;
		const FString TagsPath = QuestPublication::ConfigDir() / TEXT("SimpleQuest/SimpleQuestCompiledTags.ini");
		const auto& Module = static_cast<FSimpleQuestEditor&>(ISimpleQuestEditorModule::Get());
		const auto* Published = Module.CompiledTagRegistry.Find(Child->Package->GetName());
		TestTrue(TEXT("The published child keeps its old tags while its new model is still a draft"),
			Published && Published->Contains(Old) && !Published->Contains(New));
		// The saved parent can legitimately register the new alias for its embedded copy in the same INI.
		TestTrue(TEXT("The old standalone tag is still on disk"),
			FFileHelper::LoadFileToString(Tags, *TagsPath) && Tags.Contains(TEXT("\"") + Old.ToString() + TEXT("\"")));
		if (bCompileChild)
		{
			Step->NodeLabel = FText::FromString(TEXT("UnsavedChild"));
			Child->Graph->MarkPackageDirty();
			int32 NumCompiled = 0;
			TestTrue(TEXT("Now compile the child explicitly"), ISimpleQuestEditorModule::Get()
				.CompileQuestlineAndNeighborhood(Child->Graph, NumCompiled));
		}
		else TestTrue(TEXT("Now save the child"), SaveThroughEditor(*Editors, *Child->Graph));
	}, 0.2f));
	ADD_LATENT_AUTOMATION_COMMAND(FDelayedFunctionLatentCommand([this, Child, Parent, Filenames, Old, New, Editors, Previous, bCompileChild]
	{
		FString Tags;
		const FString TagsPath = QuestPublication::ConfigDir() / TEXT("SimpleQuest/SimpleQuestCompiledTags.ini");
		const auto& Module = static_cast<FSimpleQuestEditor&>(ISimpleQuestEditorModule::Get());
		const auto* Published = Module.CompiledTagRegistry.Find(Child->Package->GetName());
		TestTrue(TEXT("The child's own operation publishes the new tags"),
			Published && Published->Contains(New) && !Published->Contains(Old)
			&& FFileHelper::LoadFileToString(Tags, *TagsPath) && Tags.Contains(TEXT("\"") + New.ToString() + TEXT("\"")));
		TestTrue(TEXT("The published tag and redirect advance together"),
			GetDefault<UGameplayTagsSettings>()->GameplayTagRedirects.ContainsByPredicate([Old, New](const FGameplayTagRedirect& Redirect)
			{
				return Redirect.OldTagName == Old && Redirect.NewTagName == New;
			}));
		if (bCompileChild)
		{
			TArray<uint8> OnDisk;
			TestTrue(TEXT("Explicit Compile leaves the child's saved bytes intact"),
				FFileHelper::LoadFileToArray(OnDisk, *Filenames[0]) && OnDisk == Previous);
		}
		FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({Old});
		for (const auto& Fixture : {Child, Parent})
		{
			Editors->CloseAllEditorsForAsset(Fixture->Graph);
			ResetLoaders(Fixture->Package);
			FAssetRegistryModule::PackageDeleted(Fixture->Package);
		}
		for (const FString& Filename : Filenames) IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filenames[0]));
	}, 0.2f));
	return true;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestLinkedNeighborSave_ThenCompileChild, FQuestLinkedNeighborSave, "SimpleQuest.Compile.SaveDoesNotPublishUnsavedNeighbor.ThenCompileChild", QuestCompilePublicationTests::Flags)
bool FQuestLinkedNeighborSave_ThenCompileChild::RunTest(const FString&)
{
	return RunVariant(TEXT("ThenCompileChild"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestLinkedNeighborSave_ThenSaveChild, FQuestLinkedNeighborSave, "SimpleQuest.Compile.SaveDoesNotPublishUnsavedNeighbor.ThenSaveChild", QuestCompilePublicationTests::Flags)
bool FQuestLinkedNeighborSave_ThenSaveChild::RunTest(const FString&)
{
	return RunVariant(TEXT("ThenSaveChild"));
}

class FQuestSaveThenCompile : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestSaveThenCompile::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const FString PackageName = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/QL_SaveCompile");
	QuestTestFixtures::FCompileFixture Fixture(*PackageName);
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto* Step = StartFirst(*Fixture.Graph);
	if (!Step) return false;
	Step->QuestGuid = FGuid::NewGuid();
	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	FAssetRegistryModule::AssetCreated(Fixture.Graph);
	FName Original, Saved;
	ON_SCOPE_EXIT
	{
		FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({Original, Saved});
		Editors->CloseAllEditorsForAsset(Fixture.Graph);
		ResetLoaders(Fixture.Package);
		FAssetRegistryModule::PackageDeleted(Fixture.Package);
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};
	if (!Editors->OpenEditorForAsset(Fixture.Graph) || !SaveThroughEditor(*Editors, *Fixture.Graph)) return false;
	const FString Prefix = Fixture.Graph->GetCompiledIdentityTag().ToString();
	Original = FName(Prefix + TEXT(".First"));
	Saved = FName(Prefix + TEXT(".Saved"));
	const FName Latest(Prefix + TEXT(".Latest"));
	Step->NodeLabel = FText::FromString(TEXT("Saved"));
	Fixture.Graph->MarkPackageDirty();
	if (!TestTrue(TEXT("Save B and keep its publication queued"), SaveThroughEditor(*Editors, *Fixture.Graph))) return false;
	TArray<uint8> SavedBytes;
	if (!FFileHelper::LoadFileToArray(SavedBytes, *Filename)) return false;
	Step->NodeLabel = FText::FromString(TEXT("Latest"));
	Fixture.Graph->MarkPackageDirty();
	int32 Compiled = 0;
	auto& EditorModule = ISimpleQuestEditorModule::Get();
	const bool bCompiled = Scenario == TEXT("Direct") ? EditorModule.CreateCompiler()->Compile(Fixture.Graph)
		: EditorModule.CompileQuestlineAndNeighborhood(Fixture.Graph, Compiled) && Compiled == 1;
	if (!TestTrue(TEXT("Compile C in the same call stack as Save B"), bCompiled)) return false;

	TArray<uint8> DiskAfterCompile;
	TestTrue(TEXT("B is still the version saved to disk"), FFileHelper::LoadFileToArray(DiskAfterCompile, *Filename) && DiskAfterCompile == SavedBytes);
	const auto& Module = static_cast<FSimpleQuestEditor&>(ISimpleQuestEditorModule::Get());
	const auto* Published = Module.CompiledTagRegistry.Find(PackageName);
	TestTrue(TEXT("C owns the current registration"), Published && Published->Contains(Latest) && !Published->Contains(Saved));
	FString Tags, Display;
	const FString Config = QuestPublication::ConfigDir() / TEXT("SimpleQuest");
	TestTrue(TEXT("The generated tag and display data are both for C"),
		FFileHelper::LoadFileToString(Tags, *(Config / TEXT("SimpleQuestCompiledTags.ini"))) && Tags.Contains(Latest.ToString())
		&& FFileHelper::LoadFileToString(Display, *(Config / TEXT("SimpleQuestCompiledDisplay.ini"))) && Display.Contains(Latest.ToString()));
	for (FName Old : {Original, Saved})
	{
		TestTrue(TEXT("Old references reach C after the queued save and explicit compile"),
			GetDefault<UGameplayTagsSettings>()->GameplayTagRedirects.ContainsByPredicate([Old, Latest](const FGameplayTagRedirect& Redirect)
			{
				return Redirect.OldTagName == Old && Redirect.NewTagName == Latest;
			}));
	}
	return true;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestSaveThenCompile_Direct, FQuestSaveThenCompile, "SimpleQuest.Compile.ExplicitCompileSupersedesQueuedSave.Direct", QuestCompilePublicationTests::Flags)
bool FQuestSaveThenCompile_Direct::RunTest(const FString&)
{
	return RunVariant(TEXT("Direct"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestSaveThenCompile_Neighborhood, FQuestSaveThenCompile, "SimpleQuest.Compile.ExplicitCompileSupersedesQueuedSave.Neighborhood", QuestCompilePublicationTests::Flags)
bool FQuestSaveThenCompile_Neighborhood::RunTest(const FString&)
{
	return RunVariant(TEXT("Neighborhood"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestOrphanedWildcardPrereq, "SimpleQuest.Compile.WildcardPrerequisiteIgnoresOrphan",
	QuestCompilePublicationTests::Flags)
bool FQuestOrphanedWildcardPrereq::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	SetReplay(*Fixture.Graph, true);
	auto* Step = StartFirst(*Fixture.Graph);
	TArray<UQuestlineNode_Step*> Steps;
	Fixture.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	if (!Step || Steps.Num() != 2) return false;
	const FGameplayTag Victory = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Victory"));
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	Step->ObjectiveClass = UQuestCompileVictoryObjective::StaticClass();
	Step->RefreshOutcomePins();
	if (!Wire(Step, Victory.GetTagName(), Steps[1], TEXT("Activate"))) return false;
	auto* ObjectiveClass = FindFProperty<FProperty>(Step->GetClass(), GET_MEMBER_NAME_CHECKED(UQuestlineNode_Step, ObjectiveClass));
	Step->PreEditChange(ObjectiveClass);
	Step->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	FPropertyChangedEvent Change(ObjectiveClass, EPropertyChangeType::ValueSet);
	Step->PostEditChangeProperty(Change);
	auto* Stale = Step->FindPin(Victory.GetTagName(), EGPD_Output);
	if (!TestTrue(TEXT("Changing Objective Class keeps the old linked pin as an orphan"), Stale && Stale->bOrphanedPin)) return false;
	if (!Wire(Step, TEXT("Any Outcome"), Steps[1], TEXT("Prerequisites"))) return false;
	AddExpectedMessagePlain(TEXT("stale pin"), EAutomationExpectedMessageFlags::Contains, 0);
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("The first compile binds only real outcomes"), Compiler.Compile(Fixture.Graph))) return false;
	const FName Recipient = StepTag(*Fixture.Graph, TEXT("Second")).GetTagName();
	const auto* CompiledSecond = Fixture.Graph->GetCompiledNodes().FindRef(Recipient).Get();
	if (!CompiledSecond) return false;
	const FPrerequisiteExpression Before = CompiledSecond->GetPrerequisiteExpression();
	const auto CheckPlay = [&](const FPrerequisiteExpression& Expression)
	{
		const FQuestWorld Game;
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		const auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		return TestFalse(TEXT("The wildcard waits for an active outcome"), Expression.Evaluate(Facts, State))
			&& Complete(Game, *Fixture.Graph, TEXT("First"), Solved)
			&& TestTrue(TEXT("The current outcome satisfies the wildcard"), Expression.Evaluate(Facts, State));
	};
	if (!CheckPlay(Before)) return false;
	Stale->BreakAllPinLinks();
	Step->RemovePin(Stale);
	if (!Compiler.Compile(Fixture.Graph)) return false;
	const auto* Recompiled = Fixture.Graph->GetCompiledNodes().FindRef(Recipient).Get();
	if (!Recompiled) return false;
	TArray<FPrereqLeafDescriptor> BeforeLeaves, AfterLeaves;
	Before.CollectLeaves(BeforeLeaves);
	const auto& After = Recompiled->GetPrerequisiteExpression();
	After.CollectLeaves(AfterLeaves);
	const auto IsSolved = [Solved](const TArray<FPrereqLeafDescriptor>& Leaves)
	{
		return Leaves.Num() == 1 && Leaves[0].bResettableRead && Leaves[0].LeafPathIdentity == Solved.GetTagName();
	};
	return TestTrue(TEXT("Both prerequisites contain precisely the live Solved path"),
		IsSolved(BeforeLeaves) && IsSolved(AfterLeaves)
		&& BeforeLeaves[0].LeafQuestTag == AfterLeaves[0].LeafQuestTag && BeforeLeaves[0].Type == AfterLeaves[0].Type)
		&& CheckPlay(After);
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

class FQuestFreshExitPublication : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Parameters);
};

bool FQuestFreshExitPublication::RunVariant(const FString& Parameters)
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

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestFreshExitPublication_Linked, FQuestFreshExitPublication, "SimpleQuest.Compile.FreshExitPublishesReward.Linked", QuestCompilePublicationTests::Flags)
bool FQuestFreshExitPublication_Linked::RunTest(const FString&)
{
	return RunVariant(TEXT("Linked"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestFreshExitPublication_Standalone, FQuestFreshExitPublication, "SimpleQuest.Compile.FreshExitPublishesReward.Standalone", QuestCompilePublicationTests::Flags)
bool FQuestFreshExitPublication_Standalone::RunTest(const FString&)
{
	return RunVariant(TEXT("Standalone"));
}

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

class FQuestLegacyPlacementOwner : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestLegacyPlacementOwner::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const FString Dir = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/");
	QuestTestFixtures::FCompileFixture Child(*(Dir + TEXT("Child")));
	QuestTestFixtures::FCompileFixture Parent(*(Dir + TEXT("Parent")));
	QuestTestFixtures::FCompileFixture Applicant(*(Dir + TEXT("Applicant")));
	const FString ChildID = UniqueName();
	Child.Graph->SetQuestlineID(ChildID);
	TArray<UQuestlineNode_Step*> ChildSteps;
	Child.Graph->QuestlineEdGraph->GetNodesOfClass(ChildSteps);
	for (auto* Step : ChildSteps)
	{
		Step->DisplayData = nullptr;
		Step->QuestGuid = FGuid::NewGuid();
	}
	Parent.Graph->SetQuestlineID(UniqueName());
	Applicant.Graph->SetQuestlineID(UniqueName());
	FSavePackageArgs Args;
	Args.SaveFlags = SAVE_NoError;
	TUniquePtr<QuestTestFixtures::FCompileFixture> Intermediate;
	FString IntermediateFilename;
	FString SavedChildFilename;
	ON_SCOPE_EXIT
	{
		if (!SavedChildFilename.IsEmpty())
		{
			ResetLoaders(Child.Package);
			FAssetRegistryModule::PackageDeleted(Child.Package);
			IFileManager::Get().Delete(*SavedChildFilename);
			IFileManager::Get().DeleteDirectory(*FPaths::GetPath(SavedChildFilename));
		}
		if (!Intermediate) return;
		ResetLoaders(Intermediate->Package);
		FAssetRegistryModule::PackageDeleted(Intermediate->Package);
		IFileManager::Get().Delete(*IntermediateFilename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(IntermediateFilename));
	};
	UQuestlineGraph* DirectChild = Child.Graph;
	if (Scenario == TEXT("DirtyIntermediateParent"))
	{
		Intermediate = MakeUnique<QuestTestFixtures::FCompileFixture>(*(Dir + TEXT("Intermediate")));
		DirectChild = Intermediate->Graph;
		IntermediateFilename = FPackageName::LongPackageNameToFilename(Intermediate->Package->GetName(), FPackageName::GetAssetPackageExtension());
		DirectChild->SetQuestlineID(UniqueName());
		TArray<UQuestlineNode_Step*> Steps;
		DirectChild->QuestlineEdGraph->GetNodesOfClass(Steps);
		for (auto* Step : Steps) Step->DisplayData = nullptr;
		auto* Nested = AddNode<UQuestlineNode_LinkedQuestline>(*DirectChild->QuestlineEdGraph);
		Nested->LinkedGraph = Child.Graph;
		Nested->RebuildOutcomePinsFromLinkedGraph();
		if (!TestTrue(TEXT("The intermediate asset links the child"),
			Wire(EntryOf(*DirectChild->QuestlineEdGraph), TEXT("Entered"), Nested, TEXT("Activate")))) return false;
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(IntermediateFilename), true);
		FAssetRegistryModule::AssetCreated(DirectChild);
		if (!TestTrue(TEXT("Save the authored intermediate graph before its own publication"),
			UPackage::SavePackage(Intermediate->Package, DirectChild, *IntermediateFilename, Args))) return false;
		Intermediate->Package->SetDirtyFlag(false);
		FAssetRegistryModule::GetRegistry().ScanFilesSynchronous({IntermediateFilename}, true);
	}
	auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(*Parent.Graph->QuestlineEdGraph);
	Placement->NodeLabel = FText::FromString(TEXT("Placement"));
	Placement->LinkedGraph = DirectChild;
	Placement->RebuildOutcomePinsFromLinkedGraph();
	if (!TestTrue(TEXT("The parent places the child and the child has a reachable objective"),
		StartFirst(*Child.Graph) && Wire(EntryOf(*Parent.Graph->QuestlineEdGraph), TEXT("Entered"), Placement, TEXT("Activate"))))
		return false;

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile only the parent"), Compiler.Compile(Parent.Graph) && !Child.Graph->HasPublishedIdentity())) return false;
	const auto* Owners = FindFProperty<FMapProperty>(UQuestlineGraph::StaticClass(), TEXT("CompiledPlacementOwners"));
	if (!TestNotNull(TEXT("The property that did not exist in the released parent"), Owners)) return false;
	FScriptMapHelper(Owners, Owners->ContainerPtrToValuePtr<void>(Parent.Graph)).EmptyValues();

	const FString Filename = FPackageName::LongPackageNameToFilename(Parent.Package->GetName(), FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	FAssetRegistryModule::AssetCreated(Child.Graph);
	FAssetRegistryModule::AssetCreated(Parent.Graph);
	const FString ParentPackageName = Parent.Package->GetName();
	ON_SCOPE_EXIT
	{
		FAssetRegistryModule::AssetDeleted(Child.Graph);
		if (UPackage* LoadedPackage = FindPackage(nullptr, *ParentPackageName))
		{
			ResetLoaders(LoadedPackage);
			FAssetRegistryModule::PackageDeleted(LoadedPackage);
		}
		ISimpleQuestEditorModule::Get().RegisterCompiledTags(ParentPackageName, {});
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};
	if (!TestTrue(TEXT("Save a parent with the released placement metadata"), UPackage::SavePackage(Parent.Package, Parent.Graph, *Filename, Args)))
		return false;
	Parent.Package->SetDirtyFlag(false);
	auto& Registry = FAssetRegistryModule::GetRegistry();
	const FSoftObjectPath ParentPath(Parent.Graph);
	Registry.ScanFilesSynchronous({FPaths::ConvertRelativePathToFull(Filename)}, true);
	const auto OnDisk = Registry.GetAssetByObjectPath(ParentPath, true);
	if (!TestTrue(TEXT("The on-disk record names the placement and ID without a recorded owner"),
		OnDisk.IsValid() && OnDisk.GetTagValueRef<FString>(TEXT("CompiledPlacementIdentities")).Contains(ChildID)
		&& OnDisk.GetTagValueRef<FString>(TEXT("CompiledPlacementOwners")).IsEmpty())) return false;

	AddExpectedError(TEXT("is already used"), EAutomationExpectedErrorFlags::Contains, 0);
	if (Scenario == TEXT("ChildWithParentOnDisk"))
	{
		const TStrongObjectPtr<UQuestlineGraph> LiveChild(Child.Graph);
		const TStrongObjectPtr<UQuestlineGraph> LiveApplicant(Applicant.Graph);
		const TArray<UPackage*> Packages{Parent.Package};
		UPackageTools::FUnloadPackageParams Unload(Packages);
		Unload.bResetTransBuffer = false;
		Parent.Graph = nullptr;
		Parent.Package = nullptr;
		if (!TestTrue(TEXT("The old parent now exists only on disk"),
			UPackageTools::UnloadPackages(Unload) && FindPackage(nullptr, *ParentPackageName) == nullptr)) return false;
		TestTrue(TEXT("The child can publish with the old parent unloaded"), Compiler.Compile(Child.Graph));
		Parent.Graph = Cast<UQuestlineGraph>(ParentPath.ResolveObject());
		Parent.Package = Parent.Graph ? Parent.Graph->GetOutermost() : nullptr;
	}
	else if (Scenario == TEXT("DirtyLegacyParent") || Intermediate)
	{
		UQuestlineGraph* Draft = Intermediate ? Intermediate->Graph : Parent.Graph;
		const FString& DraftFilename = Intermediate ? IntermediateFilename : Filename;
		auto* Comment = NewObject<UEdGraphNode_Comment>(Draft->QuestlineEdGraph);
		Draft->QuestlineEdGraph->AddNode(Comment);
		Draft->MarkPackageDirty();
		TestTrue(TEXT("The published placement still belongs to the Child while its ancestor has a comment draft"), Compiler.Compile(Child.Graph));
		TestTrue(TEXT("Reading the published placement leaves the ancestor's file available for its next save"),
			UPackage::SavePackage(Draft->GetOutermost(), Draft, *DraftFilename, Args));
	}
	else if (Scenario == TEXT("SavedDraftRetargetsLegacyParent") || Scenario == TEXT("CopiedApplicantWithDirtyOriginal"))
	{
		Child.Graph->SetQuestlineID(UniqueName());
		if (Scenario == TEXT("CopiedApplicantWithDirtyOriginal"))
		{
			TArray<UQuestlineNode_Step*> Copied;
			Applicant.Graph->QuestlineEdGraph->GetNodesOfClass(Copied);
			if (Copied.Num() != ChildSteps.Num() || Copied.IsEmpty()) return false;
			for (int32 Index = 0; Index < Copied.Num(); ++Index) Copied[Index]->QuestGuid = ChildSteps[Index]->QuestGuid;
			SavedChildFilename = FPackageName::LongPackageNameToFilename(Child.Package->GetName(), FPackageName::GetAssetPackageExtension());
			if (!TestTrue(TEXT("Save the original child with a new ID before editing its nodes"),
				UPackage::SavePackage(Child.Package, Child.Graph, *SavedChildFilename, Args))) return false;
			Registry.ScanFilesSynchronous({SavedChildFilename}, true);
			for (auto* Removed : ChildSteps)
			{
				Removed->BreakAllNodeLinks();
				Child.Graph->QuestlineEdGraph->RemoveNode(Removed);
			}
			Child.Graph->MarkPackageDirty();
		}
		Placement->LinkedGraph = Applicant.Graph;
		Parent.Package->SetDirtyFlag(true);
		if (!TestTrue(TEXT("Save an authored draft with a different link and the old compiled placement"),
			UPackage::SavePackage(Parent.Package, Parent.Graph, *Filename, Args))) return false;
		Parent.Package->SetDirtyFlag(false);
		Registry.ScanFilesSynchronous({FPaths::ConvertRelativePathToFull(Filename)}, true);
	}
	else
	{
		TestTrue(TEXT("The old parent can compile before the child has its own publication"), Compiler.Compile(Parent.Graph));
	}

	Applicant.Graph->SetQuestlineID(ChildID);
	return TestFalse(TEXT("A different asset cannot take the saved placement's ID"), Compiler.Compile(Applicant.Graph));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestLegacyPlacementOwner_ChildWithParentOnDisk, FQuestLegacyPlacementOwner, "SimpleQuest.Compile.LegacyPlacementOwner.ChildWithParentOnDisk", QuestCompilePublicationTests::Flags)
bool FQuestLegacyPlacementOwner_ChildWithParentOnDisk::RunTest(const FString&)
{
	return RunVariant(TEXT("ChildWithParentOnDisk"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestLegacyPlacementOwner_CopiedApplicantWithDirtyOriginal, FQuestLegacyPlacementOwner, "SimpleQuest.Compile.LegacyPlacementOwner.CopiedApplicantWithDirtyOriginal", QuestCompilePublicationTests::Flags)
bool FQuestLegacyPlacementOwner_CopiedApplicantWithDirtyOriginal::RunTest(const FString&)
{
	return RunVariant(TEXT("CopiedApplicantWithDirtyOriginal"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestLegacyPlacementOwner_DirtyIntermediateParent, FQuestLegacyPlacementOwner, "SimpleQuest.Compile.LegacyPlacementOwner.DirtyIntermediateParent", QuestCompilePublicationTests::Flags)
bool FQuestLegacyPlacementOwner_DirtyIntermediateParent::RunTest(const FString&)
{
	return RunVariant(TEXT("DirtyIntermediateParent"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestLegacyPlacementOwner_DirtyLegacyParent, FQuestLegacyPlacementOwner, "SimpleQuest.Compile.LegacyPlacementOwner.DirtyLegacyParent", QuestCompilePublicationTests::Flags)
bool FQuestLegacyPlacementOwner_DirtyLegacyParent::RunTest(const FString&)
{
	return RunVariant(TEXT("DirtyLegacyParent"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestLegacyPlacementOwner_LoadedParent, FQuestLegacyPlacementOwner, "SimpleQuest.Compile.LegacyPlacementOwner.LoadedParent", QuestCompilePublicationTests::Flags)
bool FQuestLegacyPlacementOwner_LoadedParent::RunTest(const FString&)
{
	return RunVariant(TEXT("LoadedParent"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestLegacyPlacementOwner_SavedDraftRetargetsLegacyParent, FQuestLegacyPlacementOwner, "SimpleQuest.Compile.LegacyPlacementOwner.SavedDraftRetargetsLegacyParent", QuestCompilePublicationTests::Flags)
bool FQuestLegacyPlacementOwner_SavedDraftRetargetsLegacyParent::RunTest(const FString&)
{
	return RunVariant(TEXT("SavedDraftRetargetsLegacyParent"));
}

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
		TestTrue(TEXT("A registrar sees one version of the nodes, name and tags"), Compiler.bCoherent);
		TestEqual(TEXT("The public hook decides when publication begins"), Compiler.Registrations, Attempt + 1);
		TestFalse(TEXT("The tag index must not be changed behind the registrar's back"), Compiler.bAlreadyPublished);
		TestTrue(TEXT("The base hook publishes the graph"), FGameplayTag::RequestGameplayTag(
			Fixture.Graph->GetCompiledIdentityTag(), false).IsValid());
		const FQuestWorld Game;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, Reward);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		TestTrue(TEXT("The objective completes through the public API"), Complete(Game, *Fixture.Graph, TEXT("First"), Solved));
		TestEqual(TEXT("The filtered Exit never rewards on the first or subsequent compile"), Observer->Grants, 0);
	}

	QuestTestFixtures::FCompileFixture Fresh(*(TEXT("/Temp/") + UniqueName()));
	Fresh.Graph->SetQuestlineID(UniqueName());
	SetReplay(*Fresh.Graph, false);
	auto* First = StartFirst(*Fresh.Graph);
	TArray<UQuestlineNode_Step*> Steps;
	Fresh.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	if (!First || Steps.Num() != 2) return false;
	First->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	First->RefreshOutcomePins();
	if (!Wire(First, Solved.GetTagName(), Steps[1], TEXT("Prerequisites"))) return false;
	FQuestlineGraphCompiler DefaultCompiler;
	for (int32 Attempt = 0; Attempt < 2; ++Attempt)
	{
		if (!DefaultCompiler.Compile(Fresh.Graph)) return false;
		const auto* Target = Fresh.Graph->GetCompiledNodes().FindRef(StepTag(*Fresh.Graph, TEXT("Second")).GetTagName()).Get();
		if (!Target) return false;
		const auto& Nodes = Target->GetPrerequisiteExpression().Nodes;
		const auto* Path = Nodes.FindByPredicate([](const auto& Leaf) { return Leaf.Type == EPrerequisiteExpressionType::Leaf_Path; });
		if (!TestTrue(TEXT("Ordinary non-replayable path prerequisite"), Path && !Path->bResettableRead)) return false;
		const FName Expected = FQuestTagComposer::MakeNodePathFact(StepTag(*Fresh.Graph, TEXT("First")).GetTagName(), Solved.GetTagName());
		TestEqual(TEXT("The diagnostic path exists on the first compile and recompile"), Path->LeafTag.GetTagName(), Expected);
	}
	return true;
}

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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestApplyRewardOrder, "SimpleQuest.Resolver.Apply.RewardOrderAndInvalidClass",
	QuestCompilePublicationTests::Flags)
bool FQuestApplyRewardOrder::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Step = StartFirst(*Fixture.Graph);
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Fixture.Graph->QuestlineEdGraph);
	Exit->OutcomeTag = Solved;
	if (!Wire(Step, TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
	const FGuid FirstID = AddXP(*Fixture.Graph, Solved, 100);
	AssignMissingPlacementIds(*Fixture.Graph);
	const FGuid SecondID = AddXP(*Fixture.Graph, Solved, 20);
	auto& Rewards = Fixture.Graph->QuestlineRewards.FindChecked(Solved).Rewards;
	auto* First = Rewards[0].Get();
	auto* Clamp = NewObject<UClampAmountModifier>(First, NAME_None, RF_Transactional);
	FindFProperty<FIntProperty>(Clamp->GetClass(), TEXT("MaxAmount"))->SetPropertyValue_InContainer(Clamp, 10);
	AppendModifier(*First, *Clamp);

	auto& Editor = ISimpleQuestEditorModule::Get();
	TMap<FString, FString> Files;
	TArray<FString> Warnings;
	FString Error;
	if (!TestTrue(TEXT("Export the authored reward order"), Editor.ExportQuestline(Fixture.Graph, TEXT("TSV"), nullptr, Files, Warnings, Error))) return false;
	Rewards.Swap(0, 1);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;

	const auto Apply = [&](const TMap<FString, FString>& Source, FQuestInPlacePlan& Applied)
	{
		FQuestInPlacePlan Reviewed;
		if (!Editor.PlanInPlaceImport(Source, TEXT("TSV"), Fixture.Graph, nullptr, false, Reviewed, Error))
		{
			AddError(Error);
			return false;
		}
		const FScopedTransaction Transaction(INVTEXT("Apply test reward source"));
		if (Editor.ApplyInPlaceImport(Source, TEXT("TSV"), Fixture.Graph, nullptr, false, false, Reviewed, Applied, Error)) return true;
		AddError(Error);
		return false;
	};
	const auto CheckGrants = [&](const TCHAR* Message, const TArray<int32>& Expected)
	{
		const FQuestWorld Game;
		if (!Game.World) return false;
		TArray<int32> Actual;
		TStrongObjectPtr<UQuestCompileRewardObserver> A(NewObject<UQuestCompileRewardObserver>());
		TStrongObjectPtr<UQuestCompileRewardObserver> B(NewObject<UQuestCompileRewardObserver>());
		A->FirstGrant = [&] { Actual.Append(A->Amounts); };
		B->FirstGrant = [&] { Actual.Append(B->Amounts); };
		ObserveXP(Game, *A, FirstID);
		ObserveXP(Game, *B, SecondID);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		return Complete(Game, *Fixture.Graph, TEXT("First"), Solved) && TestEqual(Message, Actual, Expected);
	};
	FQuestInPlacePlan Applied;
	if (!Apply(Files, Applied)) return false;
	for (const FString& Refusal : Applied.Refusals) AddError(Refusal);
	if (!TestTrue(TEXT("Apply an order-only change"), Applied.Refusals.IsEmpty())) return false;
	if (!CheckGrants(TEXT("Grant order agrees with the exported indices"), {10, 20})) return false;
	if (!GEditor->UndoTransaction() || !CheckGrants(TEXT("Undo restores both the previous order and the clamp"), {20, 10})) return false;

	for (auto& [Name, Contents] : Files)
		Contents.ReplaceInline(TEXT("ClampAmountModifier"), TEXT("MissingAuthoredModifier"), ESearchCase::CaseSensitive);
	Applied = {};
	if (!TestTrue(TEXT("The missing modifier class refuses the staged Apply"), Apply(Files, Applied)
		&& Applied.Refusals.ContainsByPredicate([](const FString& Problem) { return Problem.Contains(TEXT("MissingAuthoredModifier")); }))) return false;
	if (!CheckGrants(TEXT("The refused Apply leaves the original reward and clamp intact"), {20, 10})) return false;
	return TestTrue(TEXT("The refused Apply preserves Redo"), GEditor->RedoTransaction())
		&& CheckGrants(TEXT("Redo grants in the authored order with the working clamp"), {10, 20});
}

class FQuestLegacyRewardEdits : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Format);
};

bool FQuestLegacyRewardEdits::RunVariant(const FString& Format)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Fixture.Graph->QuestlineEdGraph);
	Exit->OutcomeTag = Solved;
	if (!Wire(StartFirst(*Fixture.Graph), TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
	AssignMissingPlacementIds(*Fixture.Graph);
	AddXP(*Fixture.Graph, Solved, 10);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	auto& Module = ISimpleQuestEditorModule::Get();
	TMap<FString, FString> Files;
	TArray<FString> Warnings;
	FString Error;
	if (!Module.ExportQuestline(Fixture.Graph, Format, nullptr, Files, Warnings, Error)) return false;
	FJsonQuestDataFormat Json;
	FTsvQuestDataFormat Tsv;
	ISimpleQuestDataFormat& Provider = Format == TEXT("JSON") ? static_cast<ISimpleQuestDataFormat&>(Json) : Tsv;
	FQuestDataBundle Legacy;
	if (!Provider.ReadBundle(Files, Legacy)) return false;
	// HQ-PLAN. Reject invalid values in an owned child before publishing a fresh asset.
	{
		auto Invalid = Legacy;
		bool Changed = false;
		for (auto& Pair : Invalid.TablesByType)
			for (auto& Row : Pair.Value.Rows)
				if (auto* Cell = Row.Cells.Find(TEXT("Amount")))
				{
					*Cell = FQuestDataValue::MakeEmpty();
					Cell->Kind = EQuestDataValueKind::Bool;
					Cell->bBool = true;
					Changed = true;
				}
		TMap<FString, const FQuestDataRow*> Nodes;
		TSet<FString> Keys;
		FString Failure;
		FQuestCreateOutcome Created;
		if (!TestTrue(TEXT("Reward amount present"), Changed)) return false;
		const bool Accepted = QuestImport_ValidateBundle(nullptr, Invalid, Nodes, Keys, Warnings, Failure)
			&& QuestImport_CreateFromBundle(Invalid, Nodes, TEXT("/Temp"), UniqueName(), Created, Warnings, Failure, Fixture.Graph);
		TestTrue(TEXT("A bad nested amount refuses the whole import"), !Accepted && Failure.Contains(TEXT("Amount")));
	}
	const FString SelfKey = Legacy.TablesByType.FindChecked(TEXT("questline_graph")).Rows[0].Key;
	Legacy.TablesByType.Remove(TEXT("quest_reward_set"));
	FString OriginalRewardKey, EntryKey, FlatKey;
	FQuestDataRow* RewardRow = nullptr;
	for (auto& [Stem, Table] : Legacy.TablesByType)
	{
		for (FQuestDataRow& Row : Table.Rows)
		{
			const int32 Close = Row.Key.Find(TEXT("]/Rewards["));
			if (!Row.Key.StartsWith(SelfKey + TEXT("/QuestlineRewards[")) || Close == INDEX_NONE) continue;
			OriginalRewardKey = Row.Key;
			EntryKey = Row.Key.Left(Close + 1);
			FlatKey = EntryKey + TEXT(".Rewards[0]");
			Row.Key = FlatKey;
			Row.Cells.Remove(TEXT("index"));
			RewardRow = &Row;
		}
	}
	if (!TestNotNull(TEXT("Export contains a reward to render using the historical position key"), RewardRow)) return false;
	Legacy.Edges.RemoveAll([&](const auto& Edge) { return Edge.To == EntryKey; });
	for (auto& Edge : Legacy.Edges)
	{
		if (Edge.To != OriginalRewardKey) continue;
		Edge.From = SelfKey;
		Edge.To = FlatKey;
		Edge.Type = FString::Printf(TEXT("contains(%s)"), *FlatKey.Mid(SelfKey.Len() + 1));
	}
	Fixture.Graph->QuestlineRewards.Reset();
	if (!Compiler.Compile(Fixture.Graph)) return false;
	const auto ApplyAmount = [&](const TCHAR* Amount)
	{
		RewardRow->Cells.FindOrAdd(TEXT("Amount")) = FQuestDataValue::MakeNumber(Amount);
		Files.Reset();
		FQuestInPlacePlan Reviewed, Applied;
		if (!Provider.WriteBundle(Legacy, Files) || !Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Reviewed, Error)) return false;
		const FScopedTransaction Transaction(INVTEXT("Apply legacy position-keyed quest rewards"));
		const bool AppliedCleanly = Module.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, false, Reviewed, Applied, Error)
			&& Applied.Refusals.IsEmpty();
		if (!AppliedCleanly) AddError(Error + FString::Join(Applied.Refusals, TEXT(" | ")));
		return AppliedCleanly;
	};
	const auto Pays = [&](const TCHAR* Message, int32 Expected)
	{
		const auto* Compiled = Fixture.Graph->GetCompiledQuestlineRewards().Find(Fixture.Graph->GetCompiledIdentityTag());
		const auto* Set = Compiled ? Compiled->RewardsByOutcome.Find(Solved) : nullptr;
		if (!Set || Set->Rewards.Num() != 1) return TestTrue(Message, false);
		const FQuestWorld Game;
		if (!Game.World) return false;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, Set->Rewards[0]->RewardGuid);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		return Complete(Game, *Fixture.Graph, TEXT("First"), Solved) && TestEqual(Message, Observer->Amounts, TArray<int32>{Expected});
	};
	FQuestInPlacePlan Identical;
	return TestTrue(TEXT("The first legacy import succeeds before any package Save"), ApplyAmount(TEXT("10")))
		&& Pays(TEXT("The first import grants 10 XP"), 10)
		&& TestTrue(TEXT("A second import updates an existing legacy reward"), ApplyAmount(TEXT("60")))
		&& Pays(TEXT("The second import grants 60 XP"), 60)
		&& TestTrue(TEXT("Replanning the identical legacy files has no stale reward edits"),
			Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Identical, Error)
			&& !Identical.Entries.ContainsByPredicate([](const auto& Entry) { return !Entry.Changes.IsEmpty(); }))
		&& GEditor->UndoTransaction() && Pays(TEXT("Undo restores the previous legacy value"), 10)
		&& GEditor->RedoTransaction() && Pays(TEXT("Redo restores the new legacy value"), 60);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestLegacyRewardEdits_JSON, FQuestLegacyRewardEdits, "SimpleQuest.Resolver.Apply.LegacyRewardEdits.JSON", QuestCompilePublicationTests::Flags)
bool FQuestLegacyRewardEdits_JSON::RunTest(const FString&)
{
	return RunVariant(TEXT("JSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestLegacyRewardEdits_TSV, FQuestLegacyRewardEdits, "SimpleQuest.Resolver.Apply.LegacyRewardEdits.TSV", QuestCompilePublicationTests::Flags)
bool FQuestLegacyRewardEdits_TSV::RunTest(const FString&)
{
	return RunVariant(TEXT("TSV"));
}

class FQuestApplySameNamedModifiers : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Format);
};

bool FQuestApplySameNamedModifiers::RunVariant(const FString& Format)
{
	using namespace QuestCompilePublicationTests;
	const FString Root = TEXT("/Game/SimpleQuestAutomation/") + UniqueName();
	QuestTestFixtures::FCompileFixture Fixture(*(Root / TEXT("QL_Modifiers")));
	Fixture.Graph->SetQuestlineID(UniqueName());
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Fixture.Graph->QuestlineEdGraph);
	Exit->OutcomeTag = Solved;
	if (!Wire(StartFirst(*Fixture.Graph), TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
	const FGuid RewardID = AddXP(*Fixture.Graph, Solved, 100);
	UQuestRewardBase* Reward = Fixture.Graph->QuestlineRewards.FindChecked(Solved).Rewards[0];
	const auto BlueprintClass = [&](const TCHAR* Folder, UClass* Parent)
	{
		auto* Blueprint = FKismetEditorUtilities::CreateBlueprint(Parent, CreatePackage(*(Root / Folder / TEXT("BP_Adjust"))),
			TEXT("BP_Adjust"), BPTYPE_Normal);
		return Blueprint ? Blueprint->GeneratedClass.Get() : nullptr;
	};
	UClass* ClampClass = BlueprintClass(TEXT("Clamp"), UClampAmountModifier::StaticClass());
	UClass* ScaleClass = BlueprintClass(TEXT("Scale"), UScaleAmountModifier::StaticClass());
	if (!TestTrue(TEXT("The two Blueprint modifiers have the same short name and different native properties"),
		ClampClass && ScaleClass && ClampClass != ScaleClass && ClampClass->GetFName() == ScaleClass->GetFName())) return false;
	auto* Clamp = NewObject<UClampAmountModifier>(Reward, ClampClass, NAME_None, RF_Transactional);
	auto* Scale = NewObject<UScaleAmountModifier>(Reward, ScaleClass, NAME_None, RF_Transactional);
	const auto* Max = FindFProperty<FIntProperty>(ClampClass, TEXT("MaxAmount"));
	const auto* Multiplier = FindFProperty<FFloatProperty>(ScaleClass, TEXT("Multiplier"));
	const bool bResetScale = Format == TEXT("JSON");
	Max->SetPropertyValue_InContainer(Clamp, 10);
	Multiplier->SetPropertyValue_InContainer(Scale, bResetScale ? 1.0f : 2.0f);
	AppendModifier(*Reward, *Clamp);
	AppendModifier(*Reward, *Scale);
	AssignMissingPlacementIds(*Fixture.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	auto& Editor = ISimpleQuestEditorModule::Get();
	TMap<FString, FString> Files;
	TArray<FString> Warnings;
	FString Error;
	if (!Editor.ExportQuestline(Fixture.Graph, Format, nullptr, Files, Warnings, Error))
	{
		AddError(Error);
		return false;
	}
	TArray<FString> Written;
	Files.GenerateValueArray(Written);
	const FString Export = FString::Join(Written, TEXT("\n"));
	TestTrue(TEXT("The shared table covers both qualified types and both property columns"), Export.Contains(ClampClass->GetPathName())
		&& Export.Contains(ScaleClass->GetPathName()) && Export.Contains(TEXT("MaxAmount")) && Export.Contains(TEXT("Multiplier")));
	Max->SetPropertyValue_InContainer(Clamp, 11);
	Multiplier->SetPropertyValue_InContainer(Scale, 3.0f);
	if (!Compiler.Compile(Fixture.Graph)) return false;
	FQuestInPlacePlan Reviewed, Applied;
	if (!Editor.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, bResetScale, Reviewed, Error))
	{
		AddError(Error);
		return false;
	}
	{
		const FScopedTransaction Transaction(INVTEXT("Apply the two Blueprint reward modifiers"));
		if (!Editor.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, bResetScale, false, Reviewed, Applied, Error))
		{
			AddError(Error);
			return false;
		}
	}
	const auto CheckGrant = [&](const TCHAR* Message, int32 Amount)
	{
		const FQuestWorld Game;
		if (!Game.World) return false;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, RewardID);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		return Complete(Game, *Fixture.Graph, TEXT("First"), Solved) && TestEqual(Message, Observer->Amounts, TArray<int32>{Amount});
	};
	const int32 Expected = bResetScale ? 10 : 20;
	return TestTrue(TEXT("The plan applies the fields without replacing the authored classes"), Applied.Refusals.IsEmpty()
		&& Max->GetPropertyValue_InContainer(Clamp) == 10 && Multiplier->GetPropertyValue_InContainer(Scale) == (bResetScale ? 1.0f : 2.0f))
		&& CheckGrant(TEXT("Imported modifiers grant the amount from their compiled settings"), Expected)
		&& GEditor->UndoTransaction() && CheckGrant(TEXT("Undo restores both edited values"), 33)
		&& GEditor->RedoTransaction() && CheckGrant(TEXT("Redo restores both imported values"), Expected);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestApplySameNamedModifiers_JSON, FQuestApplySameNamedModifiers, "SimpleQuest.Resolver.Apply.SameNamedBlueprintModifiers.JSON", QuestCompilePublicationTests::Flags)
bool FQuestApplySameNamedModifiers_JSON::RunTest(const FString&)
{
	return RunVariant(TEXT("JSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestApplySameNamedModifiers_TSV, FQuestApplySameNamedModifiers, "SimpleQuest.Resolver.Apply.SameNamedBlueprintModifiers.TSV", QuestCompilePublicationTests::Flags)
bool FQuestApplySameNamedModifiers_TSV::RunTest(const FString&)
{
	return RunVariant(TEXT("TSV"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestLinkedVerification, "SimpleQuest.Resolver.Verification.Transitive", QuestCompilePublicationTests::Flags)
bool FQuestLinkedVerification::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture A(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture B(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture C(*(TEXT("/Temp/") + UniqueName()));
	for (auto* Source : {&A, &B, &C}) Source->Graph->SetQuestlineID(UniqueName());
	auto Link = [](UQuestlineGraph& Owner, UQuestlineGraph& Child)
	{
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(*Owner.QuestlineEdGraph);
		Placement->NodeLabel = INVTEXT("Placement");
		Placement->LinkedGraph = &Child;
		Placement->RebuildOutcomePinsFromLinkedGraph();
		return Wire(EntryOf(*Owner.QuestlineEdGraph), TEXT("Entered"), Placement, TEXT("Activate")) ? Placement : nullptr;
	};
	auto* Exit = AddNode<UQuestlineNode_Exit>(*C.Graph->QuestlineEdGraph);
	Exit->OutcomeTag = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	if (!Wire(StartFirst(*C.Graph), TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
	auto* BC = Link(*B.Graph, *C.Graph);
	if (!BC || !Link(*A.Graph, *B.Graph)) return false;
	// Warm the real chain before removing a pin. Verification must reuse the registered
	// tags, without publishing tags for the transient copy or repairing the source.
	FQuestlineGraphCompiler Published;
	for (auto* Source : {&C, &B, &A})
	{
		AssignMissingPlacementIds(*Source->Graph);
		if (!Published.Compile(Source->Graph)) return false;
	}
	// Simulate an older view of C. No wires are attached to this output.
	auto* Pin = BC->FindPin(Exit->OutcomeTag.GetTagName(), EGPD_Output);
	if (!TestNotNull(TEXT("Fixture exposes the exit"), Pin)) return false;
	const auto Output = Pin->PinName;
	BC->RemovePin(Pin);
	const auto Before = BC->Pins;
	const bool WasDirty = B.Package->IsDirty();
	const auto Copy = QuestGraphStaging::Copy(*A.Graph);
	if (!TestNotNull(TEXT("Staged authoring graph"), Copy.Get())) return false;
	FQuestlineGraphCompiler Compiler;
	TestTrue(TEXT("Can inspect the temporary graph"), Compiler.CompileForVerification(*Copy, *A.Graph));
	return TestTrue(TEXT("Verification leaves nested source pins untouched"), BC->Pins == Before && !BC->FindPin(Output, EGPD_Output) && B.Package->IsDirty() == WasDirty);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestMultiPrereqTest, "SimpleQuest.Compile.Topology.SingleCondition", QuestCompilePublicationTests::Flags)
bool FQuestMultiPrereqTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	auto& Root = *Source.Graph->QuestlineEdGraph;
	auto* First = StartFirst(*Source.Graph);
	if (!First) return false;
	auto* A = AddNode<UQuestlineNode_PrerequisiteFactTag>(Root);
	auto* B = AddNode<UQuestlineNode_PrerequisiteFactTag>(Root);
	A->FactTag = B->FactTag = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	if (!Wire(A, TEXT("Exit"), First, TEXT("Prerequisites"))) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Source.Graph)) return false;
	const auto Published = Source.Graph->GetCompiledNodes();
	TestFalse(TEXT("Interactive schema refuses a second wire"), Wire(B, TEXT("Exit"), First, TEXT("Prerequisites")));
	B->FindPinChecked(TEXT("Exit"))->MakeLinkTo(First->FindPinChecked(TEXT("Prerequisites")));
	AddExpectedMessagePlain(TEXT("Multiple prerequisite sources"), EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("Serialized assets have the same constraints"), Compiler.Compile(Source.Graph));
	TestTrue(TEXT("Reject before publication"), Published.OrderIndependentCompareEqual(Source.Graph->GetCompiledNodes()));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPolicyLifetimeTest, "SimpleQuest.Compile.Topology.Extension", QuestCompilePublicationTests::Flags)
bool FQuestPolicyLifetimeTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	struct FProbePolicy final : FQuestlineGraphTraversalPolicy
	{
		explicit FProbePolicy(int32& Visits, const UEdGraphNode*& Hidden) : Count(Visits), Excluded(Hidden) {}
		virtual bool IsContentNode(const UEdGraphNode* Node) const override
		{
			++Count;
			return Node != Excluded && FQuestlineGraphTraversalPolicy::IsContentNode(Node);
		}
		int32& Count;
		const UEdGraphNode*& Excluded;
	};
	auto& Module = ISimpleQuestEditorModule::Get();
	FQuestlineGraphCompiler OpenCompiler;
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	int32 Visits = 0;
	const UEdGraphNode* Excluded = nullptr;
	{
		Module.RegisterTraversalPolicyFactory(FQuestTraversalFactory::CreateLambda(
			[&Visits, &Excluded]() -> TUniquePtr<FQuestlineGraphTraversalPolicy> { return MakeUnique<FProbePolicy>(Visits, Excluded); }));
		ON_SCOPE_EXIT { Module.UnregisterTraversalPolicyFactory(); };
		if (!StartFirst(*Source.Graph)) return false;
		// Wiring the entry already calls the policy. Compile group destinations
		// as well so the compiler must classify a real content node itself.
		FGameplayTag Group;
		const FString Name = FQuestTagComposer::ActivationGroupNamespace + UniqueName();
		const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), {{Group, *Name}});
		auto& Graph = *Source.Graph->QuestlineEdGraph;
		auto* Listener = AddNode<UQuestlineNode_ActivationGroupExit>(Graph);
		Listener->SetGroupTag(Group);
		TArray<UQuestlineNode_Step*> Steps;
		Graph.GetNodesOfClass(Steps);
		if (Steps.Num() != 2 || !Wire(Listener, TEXT("Exit"), Steps[1], TEXT("Activate"))) return false;
		auto* Policy = &Module.GetTraversalPolicy();
		const int32 BeforeCompile = Visits;
		TestTrue(TEXT("Compile using already open compiler"), OpenCompiler.Compile(Source.Graph));
		TestTrue(TEXT("Compilation reached registered classification"), Visits > BeforeCompile);
		TestTrue(TEXT("One policy per configuration"), Policy == &Module.GetTraversalPolicy());
		const auto CanEnter = [&]
		{
			return Graph.GetSchema()->CanCreateConnection(EntryOf(Graph)->FindPinChecked(TEXT("Entered")),
				Steps[1]->FindPinChecked(TEXT("Activate"))).Response != CONNECT_RESPONSE_DISALLOW;
		};
		const auto TerminalCount = [&]
		{
			TSet<const UEdGraphPin*> Terminals;
			TSet<const UEdGraphNode*> Visited;
			Policy->CollectActivationTerminals(Listener->FindPinChecked(TEXT("Exit")), Terminals, Visited);
			return Terminals.Num();
		};
		TestTrue(TEXT("A normal step accepts an entry"), CanEnter());
		TestEqual(TEXT("The group reaches the normal terminal"), TerminalCount(), 1);
		Excluded = Steps[1];
		TestFalse(TEXT("The open graph observes changed connection policy"), CanEnter());
		TestEqual(TEXT("The same policy excludes the terminal"), TerminalCount(), 0);
		Excluded = nullptr;
	}
	const int32 End = Visits;
	TestTrue(TEXT("Open compiler returns to stock rules"), OpenCompiler.Compile(Source.Graph));
	TestEqual(TEXT("Removed factory has no further callbacks"), Visits, End);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestExitVerification, "SimpleQuest.Compile.VerificationOwners", QuestCompilePublicationTests::Flags)
bool FQuestExitVerification::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	auto& Graph = *Source.Graph->QuestlineEdGraph;
	auto* Step = StartFirst(*Source.Graph);
	Step->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	Step->RefreshOutcomePins();
	auto* Fact = AddNode<UQuestlineNode_PrerequisiteFactTag>(Graph);
	Fact->FactTag = Solved;
	auto* Gate = AddNode<UQuestlineNode_PrereqGate>(Graph);
	if (!Wire(Step, Solved.GetTagName(), Gate, TEXT("Enter")) || !Wire(Fact, TEXT("Exit"), Gate, TEXT("Prerequisites"))) return false;
	for (auto* Node : {static_cast<UEdGraphNode*>(Step), static_cast<UEdGraphNode*>(Gate)})
	{
		auto* End = AddNode<UQuestlineNode_Exit>(Graph);
		End->OutcomeTag = Solved;
		if (!Wire(Node, Node == Step ? TEXT("Any Outcome") : TEXT("Forward"), End, TEXT("Outcome"))) return false;
	}
	AssignMissingPlacementIds(*Source.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Source.Graph)) return false;
	const auto Root = Source.Graph->GetIdentityTag();
	const bool Dirty = Source.Package->IsDirty();
	const auto Check = [&](UQuestlineGraph* Model)
	{
		int32 Any = 0, Forward = 0, Named = 0;
		for (const auto& Pair : Model->GetCompiledNodes())
		{
			auto* Node = Pair.Value.Get();
			const auto CheckExit = [&](const FQuestGraphResolution& Exit)
			{
				TestTrue(TEXT("Independent owner and outcome"), Exit.GraphTag == Root && Exit.OutcomeTag == Solved && Exit.PlacementTagName == Root.GetTagName());
			};
			for (const auto& Exit : Node->GetResolvedGraphsOnAnyOutcome()) { ++Any; CheckExit(Exit); }
			for (const auto& Exit : Node->GetResolvedGraphsOnForward()) { ++Forward; CheckExit(Exit); }
			if (const auto* Path = Node->GetNextNodesByPath().Find(Solved.GetTagName())) Named += Path->NodeTags.Num();
		}
		TestEqual(TEXT("One unconditional exit"), Any, 1);
		TestEqual(TEXT("One conditional exit"), Forward, 1);
		TestEqual(TEXT("One named gate edge"), Named, 1);
	};
	Check(Source.Graph);
	int32 Count = 0;
	const auto Copy = QuestGraphStaging::Copy(*Source.Graph);
	if (!Copy || !Compiler.CompileForVerification(*Copy, *Source.Graph)) return false;
	Check(Copy.Get());
	const auto Clean = RenderQuestCompiledModel(*Copy, Count);
	for (const auto& Pair : Copy->GetCompiledNodes())
	{
		auto& Exits = const_cast<TArray<FQuestGraphResolution>&>(Pair.Value->GetResolvedGraphsOnForward());
		if (Exits.Num() == 1) Exits[0].PlacementTagName = TEXT("WrongOwner");
	}
	const auto Corrupt = RenderQuestCompiledModel(*Copy, Count);
	TestTrue(TEXT("Field-specific owner mismatch"), Clean != Corrupt && Corrupt.ContainsByPredicate([](const FString& Row)
		{ return Row.Contains(TEXT("ResolvedGraphsOnForward")) && Row.Contains(TEXT("WrongOwner")); }));
	if (!Compiler.CompileForVerification(*Copy, *Source.Graph)) return false;
	TestTrue(TEXT("Repeat rebuilds the real exit"), Clean == RenderQuestCompiledModel(*Copy, Count));
	TestEqual(TEXT("Inspection preserved author"), Source.Package->IsDirty(), Dirty);

	// Each placement has its own address but resolves the same authored graph.
	QuestTestFixtures::FCompileFixture Parent(*(TEXT("/Temp/") + UniqueName()));
	Parent.Graph->SetQuestlineID(UniqueName());
	auto& ParentGraph = *Parent.Graph->QuestlineEdGraph;
	for (const TCHAR* Label : {TEXT("Left"), TEXT("Right")})
	{
		auto* Link = AddNode<UQuestlineNode_LinkedQuestline>(ParentGraph);
		Link->NodeLabel = FText::FromString(Label);
		Link->LinkedGraph = Source.Graph;
		Link->RebuildOutcomePinsFromLinkedGraph();
		if (!Wire(EntryOf(ParentGraph), TEXT("Entered"), Link, TEXT("Activate"))) return false;
		AssignMissingPlacementIds(*Parent.Graph);
		if (FCString::Strcmp(Label, TEXT("Left")) == 0 && !Compiler.Compile(Parent.Graph)) return false;
	}
	// The root and the referenced asset exist, but the second placement is new.
	const auto Missing = FName(*(Parent.Graph->GetIdentityTag().ToString() + TEXT(".Right.First")));
	const auto Draft = QuestGraphStaging::Copy(*Parent.Graph);
	if (!Draft || !Compiler.CompileForVerification(*Draft, *Parent.Graph)) return false;
	TestTrue(TEXT("Known registered root is insufficient to claim full verification"),
		Draft->GetCompiledNodes().Contains(Missing) && Compiler.VerifiedByNameOnly());
	TestFalse(TEXT("Verification did not publish draft names"), FGameplayTag::RequestGameplayTag(Missing, false).IsValid());
	if (!Compiler.Compile(Parent.Graph)) return false;
	const auto Nested = QuestGraphStaging::Copy(*Parent.Graph);
	if (!Nested || !Compiler.CompileForVerification(*Nested, *Parent.Graph)) return false;
	for (const auto* Model : {Parent.Graph, Nested.Get(), Draft.Get()})
	{
		for (const TCHAR* Label : {TEXT("Left"), TEXT("Right")})
		{
			const auto Placement = Parent.Graph->GetIdentityTag().ToString() + TEXT(".") + Label;
			const auto* Node = Model->GetCompiledNodes().FindRef(FName(*(Placement + TEXT(".First")))).Get();
			if (!TestNotNull(TEXT("Known placed node"), Node)) return false;
			const auto& Routes = Node->GetResolvedGraphsOnAnyOutcome();
			const auto* StepNode = Cast<UQuestStep>(Node);
			const auto* Container = Cast<UQuest>(Model->GetCompiledNodes().FindRef(FName(*Placement)).Get());
			if (!StepNode || !Container) return false;
			const auto Key = FGameplayTag::RequestGameplayTag(FName(*(Placement + TEXT(".First"))));
			const auto Ancestor = FGameplayTag::RequestGameplayTag(FName(*Placement));
			TestEqual(TEXT("Contextual step"), Node->GetContextualTag(), Key);
			TestTrue(TEXT("Alias of the authored component"), Node->GetAssetScopedAliasTags().Contains(
				FGameplayTag::RequestGameplayTag(FName(*(Root.ToString() + TEXT(".First"))))));
			TestTrue(TEXT("Ancestor of the placement"), StepNode->GetAncestorContainerTags().Contains(Ancestor));
			TestTrue(TEXT("Container owns the placed step"), Container->GetInnerStepTags().Contains(Key));
			TestTrue(TEXT("Entry can reach it"), Container->GetReachableStepsForEntry({}, NAME_None).Contains(Key));
			const auto* DefaultPin = Container->GetReachableStepsByActivatePin().Find(NAME_None);
			TestTrue(TEXT("Default pin can reach it"), DefaultPin && DefaultPin->StepTags.Contains(Key));
			TestTrue(TEXT("Placed exit resolves to authored child at the expected address"), Routes.Num() == 1 &&
				Routes[0].PlacementTagName == FName(*Placement) && Routes[0].GraphTag == Root && Routes[0].OutcomeTag == Solved);
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestLinkedEntryDeactivation, "SimpleQuest.Compile.LinkedEntryDeactivation",
	QuestCompilePublicationTests::Flags)
bool FQuestLinkedEntryDeactivation::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Parent(*(TEXT("/Temp/") + UniqueName()));
	Child.Graph->SetQuestlineID(UniqueName());
	Parent.Graph->SetQuestlineID(UniqueName());
	UEdGraph& ChildRoot = *Child.Graph->QuestlineEdGraph;
	auto* ChildEntry = CastChecked<UQuestlineNode_Entry>(EntryOf(ChildRoot));
	ChildEntry->bShowDeactivationPins = true;
	FPropertyChangedEvent Changed(FindFProperty<FBoolProperty>(UQuestlineNode_Entry::StaticClass(),
		GET_MEMBER_NAME_CHECKED(UQuestlineNode_Entry, bShowDeactivationPins)));
	ChildEntry->PostEditChangeProperty(Changed);
	auto* Forward = AddNode<UQuestlineNode_AddFact>(ChildRoot);
	TArray<UQuestlineNode_Step*> Steps;
	ChildRoot.GetNodesOfClass(Steps);
	if (!TestNotNull(TEXT("Entry exposes its Deactivated output"), ChildEntry->FindPin(TEXT("Deactivated"), EGPD_Output))
		|| !TestTrue(TEXT("The child runs one objective on entry and another on deactivation through a utility node"),
		Steps.Num() == 2 && Wire(ChildEntry, TEXT("Entered"), Steps[0], TEXT("Activate"))
		&& Wire(ChildEntry, TEXT("Deactivated"), Forward, TEXT("Enter"))
		&& Wire(Forward, TEXT("Forward"), Steps[1], TEXT("Activate")))) return false;

	UEdGraph& ParentRoot = *Parent.Graph->QuestlineEdGraph;
	for (const TCHAR* Label : {TEXT("Left"), TEXT("Right")})
	{
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(ParentRoot);
		Placement->NodeLabel = FText::FromString(Label);
		Placement->LinkedGraph = Child.Graph;
		Placement->RebuildOutcomePinsFromLinkedGraph();
		if (!TestTrue(TEXT("Both copies are reachable"), Wire(EntryOf(ParentRoot), TEXT("Entered"), Placement, TEXT("Activate"))))
			return false;
	}

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the parent with both placements"), Compiler.Compile(Parent.Graph))) return false;
	for (const bool bLeft : {true, false})
	{
		const TCHAR* Placement = bLeft ? TEXT("Left") : TEXT("Right");
		const TCHAR* Second = bLeft ? TEXT("Left.Second") : TEXT("Right.Second");
		const TCHAR* OtherSecond = bLeft ? TEXT("Right.Second") : TEXT("Left.Second");
		const FQuestWorld Game;
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Parent.Graph);
		if (!TestTrue(TEXT("Both placements start before deactivation"),
			Game.IsActive(*Parent.Graph, TEXT("Left.First")) && Game.IsActive(*Parent.Graph, TEXT("Right.First")))) return false;
		USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, StepTag(*Parent.Graph, Placement));
		// The public lookup also returns aliases. Verify the contextual tag of the objective that actually started.
		const FGameplayTag OwnTag = StepTag(*Parent.Graph, Second);
		const FGameplayTag OtherTag = StepTag(*Parent.Graph, OtherSecond);
		const auto* Own = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, OwnTag);
		const auto* Other = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, OtherTag);
		TestTrue(FString::Printf(TEXT("%s starts its own deactivation objective"), Placement), Own && Own->GetOwningStepTag() == OwnTag);
		TestFalse(FString::Printf(TEXT("%s cannot start the other placement's objective"), Placement),
			Other && Other->GetOwningStepTag() == OtherTag);
	}
	return true;
}

#endif

// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestPlacementFixture.h"
#include "Tests/QuestManagerExtensionProbe.h"
#include "Settings/SimpleQuestSettings.h"
#include "HAL/IConsoleManager.h"
#include "Resolver/QuestDataFormatRegistry.h"
#include "Resolver/TsvQuestDataFormat.h"
#include "Misc/StringOutputDevice.h"
#include "Tests/QuestCompileRewardObserver.h"
#include "GameFramework/SaveGame.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/EngineVersionComparison.h"
#include "Misc/ScopeExit.h"
#include "Quests/QuestNodeBase.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "UObject/ReferenceChainSearch.h"
#include "UObject/UObjectHash.h"

#include "Tests/QuestOperationLifetimeTestSupport.h"


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRegistrationLifetime, "SimpleQuest.Ownership.OperationLifetime.Registration", QuestCompilePublicationTests::Flags)
bool FQuestRegistrationLifetime::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	TStrongObjectPtr<UQuestlineGraph> Graph(Fixture.Graph);
	Graph->SetQuestlineID(UniqueName());
	auto* First = StartFirst(*Graph);
	TArray<UQuestlineNode_Step*> Steps;
	Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	if (!First || Steps.Num() != 2) return false;
	auto* Second = Steps[1];
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	First->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	First->RefreshOutcomePins();
	FQuestlineGraphCompiler Compiler;
	if (!Wire(First, Solved.GetTagName(), Second, TEXT("Activate")) || !Compiler.Compile(Graph.Get())) return false;

	const FQuestWorld Game;
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
	bool bNotified = false;
	const auto Handle = State->OnAnyRegistryChanged.AddLambda([&]
	{
		if (bNotified) return;
		bNotified = true;
		TArray<UObject*> Objects;
		GetObjectsOfClass(UQuestNodeBase::StaticClass(), Objects);
		int32 Copies = 0;
		for (auto* Object : Objects)
		{
			if (Object->GetOuter() != Manager) continue;
			++Copies;
			QuestOperationLifetime::Retained(*this, Object);
		}
		TestEqual(TEXT("Both runtime steps already exist"), Copies, 2);
		if (!HasAnyErrors()) CollectGarbage(RF_NoFlags);
	});
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Graph.Get());
	State->OnAnyRegistryChanged.Remove(Handle);
	if (!TestTrue(TEXT("Observed first registration"), bNotified) || HasAnyErrors()) return false;
	TestFalse(TEXT("Second step waits"), Game.IsActive(*Graph, TEXT("Second")));
	auto* Live = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, StepTag(*Graph, TEXT("First")));
	if (!CompleteInstance(Live, Solved)) return false;
	TestTrue(TEXT("First step still leads to second"), Game.IsActive(*Graph, TEXT("Second")));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResetLifetime, "SimpleQuest.Ownership.OperationLifetime.Reset", QuestCompilePublicationTests::Flags)
bool FQuestResetLifetime::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	auto& Setting = GetMutableDefault<USimpleQuestSettings>()->QuestManagerClass;
	const TGuardValue<TSoftClassPtr<UQuestManagerSubsystem>> ManagerClass(Setting, UQuestManagerExtensionProbe::StaticClass());
	for (const bool Reverse : {false, true})
	{
		FCountingGraph A, B;
		if (!A.Build() || !B.Build()) return false;
		const FQuestWorld Game;
		for (auto* Graph : {Reverse ? &B : &A, Reverse ? &A : &B})
		{
			auto* Definition = Graph->Source.Graph;
			auto* Listener = NewObject<UQuestReplacementProbe>(Definition);
			Listener->Init();
			Listener->bPassive = Graph == &B;
			auto& Nodes = const_cast<TMap<FName, TObjectPtr<UQuestNodeBase>>&>(Definition->GetCompiledNodes());
			Nodes.Add(FName(Graph == &B ? TEXT("Util_ListenerB") : TEXT("Util_ListenerA")), Listener);
			if (!Graph->Start(Game)) return false;
		}
		TArray<bool> Seen;
		UQuestReplacementProbe::OnRegistration = [&](bool IsB)
		{
			Seen.Add(IsB);
			// The editor can also retain these assets. Only the manager's own GC-visible
			// references demonstrate that reset survives without that unrelated help.
			TArray<UObject*> References;
			FReferenceFinder Finder(References);
			Finder.FindReferences(Game.Instance->GetSubsystem<UQuestManagerSubsystem>());
			TestTrue(TEXT("Reset owns A throughout registration"), References.Contains(A.Source.Graph));
			TestTrue(TEXT("Reset owns B throughout registration"), References.Contains(B.Source.Graph));
			if (Seen.Num() == 1 && !HasAnyErrors()) CollectGarbage(RF_NoFlags);
		};
		ON_SCOPE_EXIT { UQuestReplacementProbe::OnRegistration = nullptr; };
		USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		TestTrue(TEXT("Both listeners registered exactly once"), Seen.Num() == 2 && Seen[0] != Seen[1]);
		TestTrue(TEXT("Reset registers without starting either quest"), !A.Get(Game) && !B.Get(Game));

		// The first callback after replacement is allowed to install a different registry.
		auto* Manager = CastChecked<UQuestManagerExtensionProbe>(Game.Instance->GetSubsystem<UQuestManagerSubsystem>());
		Seen.Reset();
		bool Accepted = false;
		Manager->BeforeStash = [&] { Accepted = USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Game.World, FSimpleQuestSaveSnapshot{}); };
		USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		TestTrue(TEXT("An empty replacement from the stash hook succeeds"), Accepted);
		TestTrue(TEXT("Only the outer reset registers the two listeners"), Seen.Num() == 2 && Seen[0] != Seen[1]);
		const auto& Paths = Manager->GetKnownLoadedGraphPaths();
		TestTrue(TEXT("The nested load owns an empty registry"), !Paths.Contains(FSoftObjectPath(A.Source.Graph)) && !Paths.Contains(FSoftObjectPath(B.Source.Graph)));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestQuickStartLifetime, "SimpleQuest.Ownership.OperationLifetime.QuickStart", QuestCompilePublicationTests::Flags)
bool FQuestQuickStartLifetime::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FQuestWorld Game;
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	auto* Type = FindObjectChecked<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveGame"));
	auto* Service = Game.Instance->GetSubsystemBase(FindObjectChecked<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveSubsystem")));
	const auto* Pending = FindFProperty<FObjectPropertyBase>(Service->GetClass(), TEXT("PendingRestore"));
	const auto* Gold = FindFProperty<FIntProperty>(Type, TEXT("GoldTotal"));
	const FString Slot = UniqueName();
	const FString Path = Slot + TEXT(".v2");
	auto* Original = UGameplayStatics::CreateSaveGameObject(Type);
	const auto* Snapshot = FindFProperty<FStructProperty>(Type, TEXT("Snapshot"));
	const auto* Level = FindFProperty<FNameProperty>(Type, TEXT("LevelName"));
	if (!Pending || !Gold || !Snapshot || !Level || !Original) return false;
	auto& Data = *Snapshot->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Original);
	if (USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Data) != EQuestSnapshotCaptureResult::Captured) return false;
	// Standalone fixture worlds have no disk package to travel to.
	Level->SetPropertyValue_InContainer(Original, FName(TEXT("/Engine/Maps/Entry")));
	Gold->SetPropertyValue_InContainer(Original, 77);
	if (!UGameplayStatics::SaveGameToSlot(Original, Path, 0)) return false;
	ON_SCOPE_EXIT { UGameplayStatics::DeleteGameInSlot(Path, 0); };

	TArray<UObject*> Previous;
	GetObjectsOfClass(Type, Previous);
	TWeakObjectPtr<UObject> Loaded;
	const auto Handle = State->OnAnyRegistryChanged.AddLambda([&]
	{
		if (Loaded.IsValid()) return;
		TArray<UObject*> Files;
		GetObjectsOfClass(Type, Files);
		Files.RemoveAll([&](UObject* File) { return Previous.Contains(File); });
		if (!TestEqual(TEXT("One newly loaded file"), Files.Num(), 1)) return;
		Loaded = Files[0];
		TestNull(TEXT("No premature publication"), Pending->GetObjectPropertyValue_InContainer(Service));
		if (QuestOperationLifetime::Retained(*this, Loaded.Get())) CollectGarbage(RF_NoFlags);
	});
	auto* Load = Service->FindFunctionChecked(TEXT("RequestLoad"));
	FStructOnScope Params(Load);
	*FindFProperty<FStrProperty>(Load, TEXT("SlotName"))->ContainerPtrToValuePtr<FString>(Params.GetStructMemory()) = Slot;
	Service->ProcessEvent(Load, Params.GetStructMemory());
	State->OnAnyRegistryChanged.Remove(Handle);
	if (!TestTrue(TEXT("File survived the callback"), Loaded.IsValid())) return false;
	TestTrue(TEXT("The same file awaits delivery"), Pending->GetObjectPropertyValue_InContainer(Service) == Loaded.Get());
	TestEqual(TEXT("Non-quest data survived"), Gold->GetPropertyValue_InContainer(Loaded.Get()), 77);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPartLifetime, "SimpleQuest.Ownership.OperationLifetime.Composite", QuestCompilePublicationTests::Flags)
bool FQuestPartLifetime::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using FProbe = UQuestEditingObjectiveProbe;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	for (bool bShared : {false, true})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		TStrongObjectPtr<FProbe> Root(Cast<FProbe>(Graph.Start(Game)));
		auto* Target = Game.World->SpawnActor<AActor>();
		if (!Root.IsValid() || !Target) return false;
		Target->SetActorHiddenInGame(true);
		TStrongObjectPtr<FProbe> View(NewObject<FProbe>());
		View->ApplyTarget = [](UObject* Object, bool bEnabled) { CastChecked<AActor>(Object)->SetActorHiddenInGame(!bEnabled); };
		Game.Instance->GetSubsystem<UQuestStateSubsystem>()->OnQuestTargetVisibility.AddDynamic(View.Get(), &FProbe::RecordTarget);
		TStrongObjectPtr<FProbe> Other(NewObject<FProbe>(Target));
		TStrongObjectPtr<FProbe> Child(NewObject<FProbe>(Root.Get()));
		Child->DispatchOnObjectiveActivated({}, {}, Graph.Tag);
		// Observe the local claim separately. A later owner could otherwise
		// prune an expired weak entry and mask a missed release.
		Child->OnEnableTarget.AddDynamic(Root.Get(), &FProbe::RecordTarget);
		Child->SetTarget(Target, true);
		if (bShared) Other->SetTarget(Target, true);
		Root->OnCompletedDeactivation = [&] { Child->DispatchOnObjectiveDeactivated(Root->GetDeactivationReason()); };
		if (!CompleteInstance(Root.Get(), Solved)) return false;
		TestEqual(TEXT("One successful child callback"), Child->CompletionHooks, 1);
		TestFalse(TEXT("Success defers release"), Root->IsReleased());
		TestFalse(TEXT("Target remains visible until release"), Target->IsHidden());

		TWeakObjectPtr<FProbe> WeakChild(Child.Get());
		Child.Reset();
		CollectGarbage(RF_NoFlags);
		TestTrue(TEXT("The child survives until its claim can be released"), WeakChild.IsValid());
		Game.World->GetTimerManager().Tick(0.01f);
		TestTrue(TEXT("Deferred release ran"), Root->IsReleased());
		if (const auto* Released = WeakChild.Get())
		{
			TestEqual(TEXT("Silent release does not repeat completion"), Released->CompletionHooks, 1);
			TestEqual(TEXT("Successful child was never interrupted"), Released->Interruptions, 0);
		}
		TestEqual(TEXT("Child releases its own claim at the tick"), Root->TargetTransitions, TArray<bool>{true, false});
		if (bShared)
		{
			TestFalse(TEXT("Other owner keeps the actor visible"), Target->IsHidden());
			TestEqual(TEXT("No transient disable"), View->TargetTransitions, TArray<bool>{true});
			Other->SetTarget(Target, false);
		}
		TestTrue(TEXT("Last release hides the actor"), Target->IsHidden());
		TestEqual(TEXT("Exactly one visibility pair"), View->TargetTransitions, TArray<bool>{true, false});
		CollectGarbage(RF_NoFlags);
		TestFalse(TEXT("No child retained past release"), WeakChild.IsValid());
	}
	return !HasAnyErrors();
}

#endif

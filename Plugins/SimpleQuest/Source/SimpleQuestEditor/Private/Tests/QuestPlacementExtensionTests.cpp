// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestPlacementFixture.h"
#include "Tests/QuestManagerExtensionProbe.h"
#include "Quests/QuestStep.h"
#include "GameFramework/SaveGame.h"
#include "Kismet/GameplayStatics.h"
#include "Settings/SimpleQuestSettings.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Misc/ScopeExit.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupEntry.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupExit.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Utilities/ScopedFixtureGameplayTags.h"
#include "Utilities/QuestTagComposer.h"
#include "BlueprintFunctionLibs/SimpleCoreBlueprintLibrary.h"
#include "Events/QuestBlockRequestEvent.h"
#include "Events/QuestUnblockedEvent.h"
#include "Events/QuestClearBlockRequestEvent.h"
#include "Events/QuestDeactivateRequestEvent.h"
#include "Nodes/Groups/QuestlineNode_PrerequisiteRuleEntry.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteFactTag.h"

// A1/F2/R2/R6/C02: cross the registration, admission and checkpoint boundaries using compiled assets.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPlacementBlockIsolation, "SimpleQuest.Ownership.CrossBoundary.BlockIsolation",
	QuestCompilePublicationTests::Flags)
bool FQuestPlacementBlockIsolation::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FPlacementGraphs Layout;
	if (!Layout.Build(false)) return false;
	auto& [Child, Left, Right] = Layout;
	const auto Standalone = StepTag(*Child.Graph, TEXT("First"));
	const auto Nested = StepTag(*Left.Graph, TEXT("Placement.First"));
	for (const bool BeforeStart : {false, true})
	{
		const FQuestWorld Game;
		API::StartQuestline(Game.World, Left.Graph);
		if (!BeforeStart) API::StartQuestline(Game.World, Child.Graph);
		auto* Linked = Cast<UQuestEditingObjectiveProbe>(API::GetActiveObjectiveForTag(Game.World, Nested));
		if (!TestNotNull(TEXT("The linked objective is active"), Linked)) return false;
		API::SetQuestBlocked(Game.World, Nested);
		if (BeforeStart) API::StartQuestline(Game.World, Child.Graph);
		auto* Single = Cast<UQuestEditingObjectiveProbe>(API::GetActiveObjectiveForTag(Game.World, Standalone));
		if (!TestTrue(TEXT("A blocked linked instance cannot prevent standalone start"), Single && Single != Linked)) continue;
		auto* Trigger = SpawnTrigger(*Game.World, FGameplayTagContainer(Standalone));
		Trigger->SendTriggerEvent();
		TestEqual(TEXT("The standalone instance progresses despite a blocked neighbour"), Single->Triggers, 1);
		TestEqual(TEXT("The blocked instance ignores the same trigger"), Linked->Triggers, 0);
		API::ClearQuestBlocked(Game.World, Nested);
		Trigger->SendTriggerEvent();
		TestTrue(TEXT("Both accept the next event after clearing the exact block"), Single->Triggers == 2 && Linked->Triggers == 1);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestEarlyBlock, "SimpleQuest.Ownership.CrossBoundary.EarlyBlock",
	QuestCompilePublicationTests::Flags)
bool FQuestEarlyBlock::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const auto Block = FQuestTagComposer::ResolveStateFactTag(Graph.Tag, EQuestStateLeaf::Blocked);
	enum class EPoint { Direct, BeforeRegistration, AfterRegistration, Withdraw };
	for (auto Point : {EPoint::Direct, EPoint::BeforeRegistration, EPoint::AfterRegistration, EPoint::Withdraw})
	{
		const FQuestWorld Source;
		TStrongObjectPtr<UQuestEditingStartObserver> Notices(NewObject<UQuestEditingStartObserver>());
		auto* Signals = Source.Instance->GetSubsystem<USignalSubsystem>();
		Signals->SubscribeRawMessage<FQuestBlockedEvent>(Graph.Tag, Notices.Get(), &UQuestEditingStartObserver::CountFeedback);
		Signals->SubscribeRawMessage<FQuestUnblockedEvent>(Graph.Tag, Notices.Get(), &UQuestEditingStartObserver::CountFeedback);
		for (int32 I = 0; I < 2; ++I) API::SetQuestBlocked(Source.World, Graph.Tag, {}, false);
		TestEqual(TEXT("Two requests publish one block"), Notices->TriggerFeedback, 1);
		TestEqual(TEXT("One contribution even before registration"), Source.Instance->GetSubsystem<UWorldStateSubsystem>()->GetFactValue(Block), 1);
		if (Point == EPoint::Withdraw)
		{
			API::ClearQuestBlocked(Source.World, Graph.Tag);
			TestNotNull(TEXT("Withdrawing before registration cancels the restriction"), Graph.Start(Source));
			continue;
		}

		if (Point == EPoint::AfterRegistration) Graph.Start(Source);
		const FQuestWorld Reader;
		if (Point != EPoint::Direct)
		{
			FSimpleQuestSaveSnapshot Snapshot;
			if (!TestEqual(TEXT("Capture an early block"), API::TryCaptureWithoutAdvancing(Source.World, Snapshot),
				EQuestSnapshotCaptureResult::Captured)) return false;
			auto* Type = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveGame"));
			const auto* Field = Type ? FindFProperty<FStructProperty>(Type, TEXT("Snapshot")) : nullptr;
			if (!Field || Field->Struct != FSimpleQuestSaveSnapshot::StaticStruct()) return false;
			auto* File = UGameplayStatics::CreateSaveGameObject(Type);
			*Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(File) = Snapshot;
			TArray<uint8> Bytes;
			if (!UGameplayStatics::SaveGameToMemory(File, Bytes)) return false;
			auto* Loaded = UGameplayStatics::LoadGameFromMemory(Bytes);
			if (!Loaded || !Loaded->IsA(Type) ||
				!RestoreChecked(*this, Reader.World, *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Loaded))) return false;
		}
		const auto& Game = Point == EPoint::Direct ? Source : Reader;
		if (Point != EPoint::AfterRegistration) Graph.Start(Game);
		API::ActivateQuest(Game.World, Graph.Tag);
		TestTrue(TEXT("The query still sees the restriction"), API::IsQuestBlocked(Game.World, Graph.Tag));
		TestNull(TEXT("Admission sees the same early block"), Graph.Get(Game));
		for (int32 I = 0; I < 2; ++I) API::ClearQuestBlocked(Game.World, Graph.Tag);
		if (Point == EPoint::Direct) TestEqual(TEXT("Two clears publish one unblock"), Notices->TriggerFeedback, 2);
		TestFalse(TEXT("The registered owner can withdraw the early block"), API::IsQuestBlocked(Game.World, Graph.Tag));
		TestNull(TEXT("Clearing never retries activation"), Graph.Get(Game));
		API::ActivateQuest(Game.World, Graph.Tag);
		TestNotNull(TEXT("An explicit retry succeeds"), Graph.Get(Game));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestAddressedReplay, "SimpleQuest.Ownership.CrossBoundary.AddressedReplay",
	QuestCompilePublicationTests::Flags)
bool FQuestAddressedReplay::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FPlacementGraphs Layout;
	if (!Layout.Build(false)) return false;
	auto& [Child, Left, Right] = Layout;
	FAssetRegistryModule::AssetCreated(Left.Graph);
	ON_SCOPE_EXIT { FAssetRegistryModule::AssetDeleted(Left.Graph); };
	const auto Standalone = StepTag(*Child.Graph, TEXT("First"));
	const auto Nested = StepTag(*Left.Graph, TEXT("Placement.First"));
	const auto Sibling = StepTag(*Right.Graph, TEXT("Placement.First"));
	const auto Outcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	// An unresolved direct block must not migrate to an alias registered later.
	{
		const FQuestWorld Early;
		auto* Facts = Early.Instance->GetSubsystem<UWorldStateSubsystem>();
		const auto DirectBlock = FQuestTagComposer::ResolveStateFactTag(Standalone, EQuestStateLeaf::Blocked);
		const auto LinkedBlock = FQuestTagComposer::ResolveStateFactTag(Nested, EQuestStateLeaf::Blocked);
		API::SetQuestBlocked(Early.World, Standalone, {}, false);
		API::StartQuestline(Early.World, Left.Graph);
		API::SetQuestPlacementBlocked(Early.World, Standalone, true);
		TestFalse(TEXT("An absent exact owner cannot borrow a registered sibling"), Facts->HasFact(LinkedBlock));
		API::SetQuestBlocked(Early.World, Standalone, {}, false);
		TestEqual(TEXT("Repeating an early block cannot add a second contribution"), Facts->GetFactValue(DirectBlock), 1);
		TestFalse(TEXT("The linked instance did not inherit it"), Facts->HasFact(LinkedBlock));
		API::SetQuestBlocked(Early.World, Nested, {}, false);
		for (int32 I = 0; I < 2; ++I) API::ClearQuestBlocked(Early.World, Standalone);
		TestEqual(TEXT("Withdrawing twice leaves the linked contribution"), Facts->GetFactValue(DirectBlock), 1);
		TestTrue(TEXT("The linked instance owns the remaining block"), Facts->HasFact(LinkedBlock));
		API::StartQuestline(Early.World, Child.Graph);
		TestNotNull(TEXT("The standalone step can start"), API::GetActiveObjectiveForTag(Early.World, Standalone));
		API::SetQuestPlacementBlocked(Early.World, Standalone, true);
		TestEqual(TEXT("Two independently blocked owners"), Facts->GetFactValue(DirectBlock), 2);
		API::ClearQuestBlocked(Early.World, Standalone);
		TestEqual(TEXT("The ambiguous legacy call stays inert"), Facts->GetFactValue(DirectBlock), 2);
		API::SetQuestPlacementBlocked(Early.World, Standalone, false);
		TestTrue(TEXT("Explicit clear leaves only the linked owner"), Facts->GetFactValue(DirectBlock) == 1 && Facts->HasFact(LinkedBlock));
		auto* Other = API::GetActiveObjectiveForTag(Early.World, Nested);
		if (!TestTrue(TEXT("Both owners remain active without requested deactivation"),
			Other && API::GetActiveObjectiveForTag(Early.World, Standalone))) return false;
		FQuestBlockRequestEvent Stop(Standalone, EDeactivationSource::External, {}, true);
		Stop.bExactPlacement = true;
		Early.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.BlockRequest")), Stop);
		TestNull(TEXT("Block and deactivate address the same instance"), API::GetActiveObjectiveForTag(Early.World, Standalone));
		TestTrue(TEXT("Deactivation leaves the linked objective intact"), Other == API::GetActiveObjectiveForTag(Early.World, Nested));
	}
	const FQuestWorld Game;
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	if (!TestTrue(TEXT("An unstarted graph publishes a second perspective"), State->ResolveCanonicalTags(Standalone).Contains(Nested))) return false;
	auto Count = [&](FGameplayTag Tag) { return Facts->GetFactValue(FQuestTagComposer::ResolvePathFactTag(Tag, Outcome.GetTagName())); };
	API::StartQuestline(Game.World, Child.Graph);
	API::ResetQuestRunState(Game.World, Standalone);
	if (!CompleteInstance(API::GetActiveObjectiveForTag(Game.World, Standalone), Outcome)) return false;
	if (!TestEqual(TEXT("Standalone owns a path"), Count(Standalone), 1)) return false;
	const auto History = State->GetResolutionCount(Standalone);
	API::ResetQuestRunState(Game.World, Standalone);
	TestEqual(TEXT("A catalog alias cannot veto the only registered target"), Count(Standalone), 0);
	TestEqual(TEXT("Replay keeps recorded resolutions"), State->GetResolutionCount(Standalone), History);

	API::ActivateQuest(Game.World, Standalone);
	if (!CompleteInstance(API::GetActiveObjectiveForTag(Game.World, Standalone), Outcome)) return false;
	API::StartQuestline(Game.World, Left.Graph);
	API::StartQuestline(Game.World, Right.Graph);
	for (const auto Address : {Nested, Sibling})
		if (!CompleteInstance(API::GetActiveObjectiveForTag(Game.World, Address), Outcome)) return false;
	API::ResetQuestRunState(Game.World, Standalone);
	TestTrue(TEXT("An ambiguous request cannot reset either linked placement"), Count(Nested) == 1 && Count(Sibling) == 1);
	TestEqual(TEXT("All three paths contribute to the common view"), Count(Standalone), 3);
	API::ResetQuestPlacementRunState(Game.World, Standalone);
	TestTrue(TEXT("A contextual reset retires only the standalone path"), Count(Standalone) == 2 && Count(Nested) == 1 && Count(Sibling) == 1);
	FSimpleQuestSaveSnapshot Replay;
	if (!TestEqual(TEXT("Capture both linked outcomes"), API::TryCaptureWithoutAdvancing(Game.World, Replay),
			EQuestSnapshotCaptureResult::Captured)) return false;
	API::ResetQuestRunState(Game.World, Nested);
	TestTrue(TEXT("The exact reset retires one contribution"), Count(Nested) == 0 && Count(Sibling) == 1 && Count(Standalone) == 1);
	if (!RestoreChecked(*this, Game.World, Replay)) return false;
	API::ResetQuestRunState(Game.World, Standalone);
	TestTrue(TEXT("Ambiguity survives reload"), Count(Nested) == 1 && Count(Sibling) == 1);
	API::ResetQuestRunState(Game.World, Sibling);
	TestTrue(TEXT("The other copy can be reset after reload"), Count(Nested) == 1 && Count(Sibling) == 0 && Count(Standalone) == 1);
	return !HasAnyErrors();
}

// An existing manager may build its own progress map without ever calling Super.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCaptureKeys, "SimpleQuest.Ownership.CrossBoundary.CaptureKeys",
    QuestCompilePublicationTests::Flags)
bool FQuestCaptureKeys::RunTest(const FString&)
{
    using namespace QuestCompilePublicationTests;
    using API = USimpleQuestBlueprintLibrary;
    using Result = EQuestSnapshotCaptureResult;
    auto& Setting = GetMutableDefault<USimpleQuestSettings>()->QuestManagerClass;
    const TGuardValue<TSoftClassPtr<UQuestManagerSubsystem>> ManagerClass(Setting, UQuestManagerExtensionProbe::StaticClass());
    FCountingGraph Graph;
    if (!Graph.Build()) return false;
    const FQuestWorld Game;
    auto* Manager = CastChecked<UQuestManagerExtensionProbe>(Game.Instance->GetSubsystem<UQuestManagerSubsystem>());
    auto* Objective = Graph.Start(Game);
    if (!TestNotNull(TEXT("Start the counting objective"), Objective)) return false;
    Objective->SetCurrentElements(2);
    const auto* Step = CastChecked<UQuestStep>(Objective->GetOuter());
    const FGuid OldKey = Step->GetQuestGuid();

    FSimpleQuestSaveSnapshot Native;
    if (!TestEqual(TEXT("Current implementation can save"), API::TryCaptureWithoutAdvancing(Game.World, Native),
        Result::Captured) || !TestEqual(TEXT("One current placement"), Native.ObjectiveStates.Num(), 1)) return false;
    const FGuid Key = Native.ObjectiveStates.CreateConstIterator().Key();
    if (!TestTrue(TEXT("A rooted placement has its own key"), Key != OldKey && Native.RequiredPlacements.Contains(Key)))
        return false;

    Manager->ProgressOverride = [Step, Objective]
    {
        TMap<FGuid, FSimpleQuestObjectiveSaveState> Progress;
        Progress.Add(Step->GetQuestGuid(), Objective->CaptureObjectiveState());
        return Progress;
    };
    FSimpleQuestSaveSnapshot Saved;
    const auto Status = API::TryCaptureWithoutAdvancing(Game.World, Saved);
    TestEqual(TEXT("Legacy progress keyed by the step GUID is accepted"), Status, Result::Captured);
    TestTrue(TEXT("Only the canonical key is serialized"),
        Saved.ObjectiveStates.Num() == 1 && Saved.ObjectiveStates.Contains(Key));
    Manager->ProgressOverride = [Key, OldKey, Objective]
    {
        TMap<FGuid, FSimpleQuestObjectiveSaveState> Progress;
        Progress.Add(Key, Objective->CaptureObjectiveState());
        Progress.Add(OldKey, Objective->CaptureObjectiveState());
        return Progress;
    };
    FSimpleQuestSaveSnapshot Mixed;
    TestEqual(TEXT("Two entries cannot claim the same placement"), API::TryCaptureWithoutAdvancing(Game.World, Mixed),
        Result::Unavailable);
    Manager->ProgressOverride = nullptr;
    if (Status != Result::Captured) return false;

    // Two independently saved roots can contain the same authored step. There is no first-wins rule.
    FCountingGraph Other;
    auto* SecondRoot = Other.Source.Graph;
    SecondRoot->SetQuestlineID(UniqueName());
    auto* Twin = StartFirst(*SecondRoot);
    if (!Twin) return false;
    Twin->QuestGuid = OldKey;
    Twin->ObjectiveClass = UCountingQuestObjective::StaticClass();
    Twin->NumberOfElements = 3;
    FQuestlineGraphCompiler Compiler;
    if (!Compiler.Compile(SecondRoot)) return false;
    Other.Tag = StepTag(*SecondRoot, TEXT("First"));
    auto* Second = Other.Start(Game);
    if (!TestNotNull(TEXT("Both roots are live"), Second)) return false;
    const auto* TwinStep = CastChecked<UQuestStep>(Second->GetOuter());
    if (!TestEqual(TEXT("Same legacy key"), TwinStep->GetQuestGuid(), OldKey)) return false;
    const FGuid TwinKey = Manager->GetNodeSaveKey(*TwinStep);
    TestTrue(TEXT("The subclass can identify both owners"), Key == Manager->GetNodeSaveKey(*Step) && TwinKey != Key);
    Manager->ProgressOverride = [=]
    {
        TMap<FGuid, FSimpleQuestObjectiveSaveState> Progress;
        Progress.Add(OldKey, Objective->CaptureObjectiveState());
        Progress.Add(TwinKey, Second->CaptureObjectiveState());
        return Progress;
    };
    TestEqual(TEXT("One scoped record cannot make an ambiguous GUID unique"),
        API::TryCaptureWithoutAdvancing(Game.World, Mixed), Result::Unavailable);
    Manager->ProgressOverride = nullptr;
    TestEqual(TEXT("Both scoped records remain saveable"), API::TryCaptureWithoutAdvancing(Game.World, Mixed),
        Result::Captured);

    const FQuestWorld Read;
    if (!RestoreChecked(*this, Read.World, Saved)) return false;
    const auto* Resumed = Graph.Get(Read);
    return TestTrue(TEXT("Legacy capture resumes at two of three"), Resumed && Resumed->GetCurrentElements() == 2);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestManagerExtension, "SimpleQuest.Ownership.CrossBoundary.ManagerExtension",
	QuestCompilePublicationTests::Flags)
bool FQuestManagerExtension::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	auto& Setting = GetMutableDefault<USimpleQuestSettings>()->QuestManagerClass;
	const TGuardValue<TSoftClassPtr<UQuestManagerSubsystem>> ManagerClass(Setting, UQuestManagerExtensionProbe::StaticClass());
	// The extension controls provenance. It does not have to reconstruct the caller's payload.
	for (bool Reactivate : {false, true})
	{
		const FQuestWorld Session;
		auto* Extension = CastChecked<UQuestManagerExtensionProbe>(Session.Instance->GetSubsystem<UQuestManagerSubsystem>());
		FQuestObjectiveActivationParams Request;
		Request.Instigator = Session.World->SpawnActor<AActor>();
		if (!Request.Instigator.IsValid()) return false;
		if (Reactivate)
		{
			if (!Graph.Start(Session)) return false;
			API::DeactivateQuest(Session.World, Graph.Tag, {});
			if (Graph.Get(Session)) return false;
			Extension->OverrideProvenance = EQuestActivationProvenance::InitialEntry;
			API::ActivateQuest(Session.World, Graph.Tag, Request);
		}
		else
		{
			Extension->OverrideProvenance = EQuestActivationProvenance::ExternalAPI;
			API::StartQuestline(Session.World, Graph.Source.Graph, Request);
		}
		auto* Target = Graph.Get(Session);
		if (!TestNotNull(TEXT("Override reached the intended step"), Target)) return false;
		const auto& Received = CastChecked<UQuestStep>(Target->GetOuter())->GetReceivedRuntimeContext();
		TestTrue(TEXT("Super uses the adjusted provenance"), Received.Provenance == Extension->OverrideProvenance.GetValue());
		TestTrue(Reactivate ? TEXT("Reactivation keeps the actor") : TEXT("Entry keeps the actor"),
			Received.IncomingParams.Instigator == Request.Instigator);
	}
	// T03/T05. Super remains a valid native entry point, but cannot inherit a retired request.
	for (bool Reset : {false, true})
	{
		const FQuestWorld Session;
		auto* Extension = Cast<UQuestManagerExtensionProbe>(Session.Instance->GetSubsystem<UQuestManagerSubsystem>());
		if (!TestNotNull(TEXT("Configured manager"), Extension)) return false;
		Extension->BeforeActivate = [&]
		{
			if (Reset) API::ResetQuestState(Session.World);
			else API::EndQuestlineRun(Session.World, Graph.Source.Graph);
		};
		FQuestObjectiveActivationParams Request;
		Request.Instigator = Session.World->SpawnActor<AActor>();
		API::StartQuestline(Session.World, Graph.Source.Graph, Request);
		auto* Active = Graph.Get(Session);
		if (!TestNotNull(TEXT("Explicit Super still activates the registered entry"), Active)) return false;
		TestFalse(Reset ? TEXT("No inherited initiator after Reset") : TEXT("No inherited initiator after EndRun"),
			CastChecked<UQuestStep>(Active->GetOuter())->GetReceivedRuntimeContext().IncomingParams.Instigator.IsValid());
	}
	const FQuestWorld Game;
	auto* Manager = Cast<UQuestManagerExtensionProbe>(Game.Instance->GetSubsystem<UQuestManagerSubsystem>());
	if (!TestNotNull(TEXT("The configured subclass handles ordinary game commands"), Manager)) return false;
	FCountingGraph Passive;
	if (!Passive.Build()) return false;
	Manager->Extra = FSoftObjectPath(Passive.Source.Graph);
	for (auto* Definition : {Graph.Source.Graph, Passive.Source.Graph})
	{
		auto* Listener = NewObject<UQuestReplacementProbe>(Definition);
		Listener->Init();
		Listener->bPassive = Definition == Passive.Source.Graph;
		auto& Nodes = const_cast<TMap<FName, TObjectPtr<UQuestNodeBase>>&>(Definition->GetCompiledNodes());
		Nodes.Add(Listener->bPassive ? FName(TEXT("Util_PassiveProbe")) : FName(TEXT("Util_ReplacementProbe")), Listener);
	}
	UQuestReplacementProbe::ValueOnReplacement = -1;
	UQuestReplacementProbe::ReadPeer = [&]()
	{
		const auto* Current = Graph.Get(Game);
		return Current ? Current->GetCurrentElements() : 0;
	};
	ON_SCOPE_EXIT { UQuestReplacementProbe::ReadPeer = nullptr; };
	UQuestReplacementProbe::Refreshes = 0;
	Manager->bAdjustPolicy = true;
	FQuestObjectiveActivationParams Params;
	Params.Instigator = Game.World->SpawnActor<AActor>();
	API::StartQuestline(Game.World, Graph.Source.Graph, Params);
	Manager->bAdjustPolicy = false;
	auto* Objective = Graph.Get(Game);
	if (!TestNotNull(TEXT("The override can call the normal implementation"), Objective)) return false;
	TestTrue(TEXT("A policy override keeps the originating actor"),
		CastChecked<UQuestStep>(Objective->GetOuter())->GetReceivedRuntimeContext().IncomingParams.Instigator == Params.Instigator);
	Manager->Exclude = FSoftObjectPath(Graph.Source.Graph);
	FSimpleQuestSaveSnapshot Incomplete;
	TestTrue(TEXT("A save cannot silently discard a live owner"),
		API::TryCaptureWithoutAdvancing(Game.World, Incomplete) != EQuestSnapshotCaptureResult::Captured);
	Manager->Exclude.Reset();
	Objective->SetCurrentElements(2);
	const auto Hold = API::HoldQuestAdvancement(Game.World, Graph.Tag, TEXT("Extension"));
	API::ReleaseQuestAdvancement(Game.World, Hold);
	API::HoldQuestAdvancement(Game.World, Graph.Tag, TEXT("Capture"));
	API::CaptureQuestState(Game.World);
	FSimpleQuestSaveSnapshot Saved;
	if (!TestEqual(TEXT("Capture from subclass"), API::TryCaptureWithoutAdvancing(Game.World, Saved),
		EQuestSnapshotCaptureResult::Captured)) return false;
	TestTrue(TEXT("The hook contributes a passive graph to the snapshot"), Saved.ActiveGraphs.Contains(Manager->Extra));
	// Retain the failed assertion, but exercise replacement even with a broken graph selector.
	auto Control = Saved;
	Control.ActiveGraphs.AddUnique(Manager->Extra);
	if (!RestoreChecked(*this, Game.World, Control)) return false;
	TestEqual(TEXT("The passive extension reads the restored progress in the active graph"),
		UQuestReplacementProbe::ValueOnReplacement, 2);
	TestNull(TEXT("Restoring a passive graph does not start it"), Passive.Get(Game));
	Manager->Extra.Reset();
	TestEqual(TEXT("The replacement instance is refreshed once after registration"), UQuestReplacementProbe::Refreshes, 1);
	TStrongObjectPtr<UQuestReplacementProbe> Waiting(UQuestReplacementProbe::Current.Get());
	if (!Waiting) return false;
	Waiting->Begin(Passive.Tag.GetTagName());
	TestNull(TEXT("The extension can postpone its output"), Passive.Get(Game));
	Waiting->Resume();
	TestNotNull(TEXT("ForwardActivation can resume a current native node after Activate returns"), Passive.Get(Game));
	API::DeactivateQuest(Game.World, Passive.Tag);
	if (!TestNull(TEXT("The receiver can be reused"), Passive.Get(Game))) return false;
	Waiting->Begin(Passive.Tag.GetTagName());
	Waiting->OnNodeForwardActivated.ExecuteIfBound(Waiting.Get());
	TestNotNull(TEXT("A native node can also emit the original output after returning"), Passive.Get(Game));
	API::DeactivateQuest(Game.World, Passive.Tag);
	if (!TestNull(TEXT("A new operation starts without the preceding receiver"), Passive.Get(Game))) return false;
	auto* Resumed = Graph.Get(Game);
	TestTrue(TEXT("The subclass resumes the same progress"), Resumed && Resumed->GetCurrentElements() == 2);
	if (!CompleteInstance(Resumed, FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) return false;
	Waiting->Begin(Passive.Tag.GetTagName());
	const auto Old = Waiting->BindForwardActivation();
	API::EndQuestlineRun(Game.World, Graph.Source.Graph);
	Waiting->Begin(Passive.Tag.GetTagName());
	const auto Current = Waiting->BindForwardActivation();
	Old.ExecuteIfBound();
	TestNull(TEXT("An old continuation cannot borrow the new activation"), Passive.Get(Game));
	Current.ExecuteIfBound();
	TestNotNull(TEXT("The current continuation still advances the graph"), Passive.Get(Game));
	API::ResetQuestRunState(Game.World, Graph.Tag);
	API::EndQuestlineRun(Game.World, Graph.Source.Graph);
	for (FName Hook : TArray<FName>{TEXT("ActivateQuestlineGraph"), TEXT("RegisterQuestlineGraph"), TEXT("ActivateNodeByTag"),
		TEXT("HoldQuestAdvancement"), TEXT("ReleaseQuestAdvancement"), TEXT("CaptureDeferredActivations"), TEXT("CaptureObjectiveStates"),
		TEXT("StashPendingRestore"), TEXT("RestorePendingGraphs"), TEXT("RestoreQuestlineGraph"), TEXT("ChainToNextNodes"),
		TEXT("ResetQuestRunState"), TEXT("EndQuestlineRun"), TEXT("EndAllQuestlineRuns")})
		TestTrue(Hook.ToString(), Manager->Calls.Contains(Hook));

	const auto Before = [&](FName A, FName B)
	{
		TestTrue(A.ToString() + TEXT(" before ") + B.ToString(), Manager->Calls.IndexOfByKey(A) < Manager->Calls.IndexOfByKey(B));
	};
	Before(TEXT("CaptureDeferredActivations"), TEXT("CaptureObjectiveStates"));
	Before(TEXT("StashPendingRestore"), TEXT("RestorePendingGraphs"));
	Before(TEXT("RestorePendingGraphs"), TEXT("RestoreQuestlineGraph"));
	// New Game starts in a world that still has registrations. Travel removes the source
	// registry immediately and has no destination until the map opens.
	API::ResetQuestState(Game.World);
	TestEqual(TEXT("A custom passive node receives New Game"), UQuestReplacementProbe::Refreshes, 2);
	TestEqual(TEXT("The passive extension recomputes against the empty world"), UQuestReplacementProbe::ValueOnReplacement, 0);
	Waiting->Resume();
	TestNull(TEXT("The old response is retired by New Game"), Passive.Get(Game));
	Waiting->Begin(Passive.Tag.GetTagName());
	Waiting->Resume();
	TestNull(TEXT("Removed native nodes cannot obtain a new execution"), Passive.Get(Game));
	TestTrue(TEXT("Requesting a travel restore calls the configured manager"), API::TryApplyQuestSnapshot(Game.World, Saved, true));
	TestTrue(TEXT("Travel callback reached"), Manager->Calls.Contains(TEXT("ArmRestoreOnNextLevelLoad")));
	TestTrue(TEXT("Capture drained the hold"), Manager->Calls.Contains(TEXT("ReleaseAllQuestAdvancementHolds")));
	API::ResetQuestState(Game.World);
	TestEqual(TEXT("An unloaded map never receives the destination notification"), UQuestReplacementProbe::Refreshes, 2);
	Manager->Calls.Reset();
	for (auto* Hook : {&Manager->AfterStash, &Manager->BeforeStash})
	{
		*Hook = [&] { API::ResetQuestState(Game.World); };
		TestFalse(TEXT("Reset in a legacy hook retires the outer operation"), API::TryApplyQuestSnapshot(Game.World, Saved));
		TestTrue(TEXT("Dispatch reaches the configured reset"), Manager->Calls.Contains(TEXT("ResetQuestState")));
		FSimpleQuestSaveSnapshot Empty;
		TestEqual(TEXT("Old obligations cannot leak back into the new session"), API::TryCaptureWithoutAdvancing(Game.World, Empty),
			EQuestSnapshotCaptureResult::Captured);
		TestTrue(TEXT("Fresh session remains empty"), Empty.RequiredPlacements.IsEmpty() && Empty.ActiveGraphs.IsEmpty());
	}

	// Complete the objective while its exit is gated, then retire the run inside the save hook.
	FCountingGraph Pending;
	TArray<UQuestlineNode_Step*> Steps;
	Pending.Source.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	if (Steps.Num() != 2) return false;
	Steps[0]->PrerequisiteGateMode = EPrerequisiteGateMode::GatesCompletion;
	auto* Condition = AddNode<UQuestlineNode_PrerequisiteFactTag>(*Pending.Source.Graph->QuestlineEdGraph);
	Condition->FactTag = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	if (!Wire(Condition, TEXT("Exit"), Steps[0], TEXT("Prerequisites")) ||
		!Pending.Build(UQuestEditingObjectiveProbe::StaticClass()) ||
		!CompleteInstance(Pending.Start(Game), Condition->FactTag)) return false;
	FSimpleQuestSaveSnapshot InFlight;
	if (!TestTrue(TEXT("The exit is still pending"), API::TryCaptureWithoutAdvancing(Game.World, InFlight)
		== EQuestSnapshotCaptureResult::Captured && InFlight.DeferredCompletions.Num() == 1)) return false;
	Manager->AfterDeferred = [&] { API::EndQuestlineRun(Game.World, Pending.Source.Graph); };
	TestEqual(TEXT("Retiring the run invalidates the in-flight read"), API::TryCaptureWithoutAdvancing(Game.World, InFlight),
		EQuestSnapshotCaptureResult::Busy);
	TestEqual(TEXT("A torn snapshot cannot be applied"), InFlight.Version, FSimpleQuestSaveSnapshot::InvalidVersion);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRegisteredCheckpoint, "SimpleQuest.Ownership.CrossBoundary.RegisteredCheckpoint",
	QuestCompilePublicationTests::Flags)
bool FQuestRegisteredCheckpoint::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	FGameplayTag Group;
	const FString Name = FQuestTagComposer::ActivationGroupNamespace + UniqueName();
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), {{Group, *Name}});
	auto* Sender = AddNode<UQuestlineNode_ActivationGroupEntry>(*A.Source.Graph->QuestlineEdGraph);
	Sender->SetGroupTag(Group);
	auto* Listener = AddNode<UQuestlineNode_ActivationGroupExit>(*B.Source.Graph->QuestlineEdGraph);
	Listener->SetGroupTag(Group);
	TArray<UQuestlineNode_Step*> Steps;
	B.Source.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	if (Steps.Num() != 2 || !Wire(Listener, TEXT("Exit"), Steps[1], TEXT("Activate")) || !A.Build() || !B.Build()) return false;
	// A's setter warms B through the asset registry in both worlds. No signal starts B.
	FAssetRegistryModule::AssetCreated(B.Source.Graph);
	ON_SCOPE_EXIT { FAssetRegistryModule::AssetDeleted(B.Source.Graph); };
	const FQuestWorld Game;
	if (!A.Start(Game) || !TestNull(TEXT("The listener has no live step"), B.Get(Game))) return false;
	API::SetQuestBlocked(Game.World, B.Tag);
	const auto Block = FQuestTagComposer::ResolveStateFactTag(B.Tag, EQuestStateLeaf::Blocked);
	if (!TestTrue(TEXT("The registered listener was blocked"), Game.Instance->GetSubsystem<UWorldStateSubsystem>()->HasFact(Block))) return false;
	FSimpleQuestSaveSnapshot Saved;
	if (!TestEqual(TEXT("Capture dormant owner"), API::TryCaptureWithoutAdvancing(Game.World, Saved),
		EQuestSnapshotCaptureResult::Captured) || !TestTrue(TEXT("Snapshot includes a local block"), Saved.BlockedPlacements.Num() == 1)) return false;
	const FQuestWorld Reader;
	if (!RestoreChecked(*this, Reader.World, Saved)) return false;
	auto* Facts = Reader.Instance->GetSubsystem<UWorldStateSubsystem>();
	TestTrue(TEXT("Restore preserves the block without running the listener"), Facts->HasFact(Block) && !B.Get(Reader));
	API::ClearQuestBlocked(Reader.World, B.Tag);
	TestFalse(TEXT("A dormant owner can withdraw its restored block"), Facts->HasFact(Block));
	TestNull(TEXT("Unblocking never runs the listener"), B.Get(Reader));
	TestNotNull(TEXT("First explicit start still works"), B.Start(Reader));

	API::ResetQuestState(Reader.World);
	API::SetQuestBlocked(Reader.World, B.Tag, {}, false);
	TestEqual(TEXT("A warmed listener starts the new session without an old local block"), Facts->GetFactValue(Block), 1);

	const FQuestWorld Current;
	auto* Live = A.Start(Current);
	if (!Live) return false;
	Live->SetCurrentElements(2);
	const FGuid BlockedKey = *Saved.BlockedPlacements.CreateConstIterator();
	Saved.RequiredPlacements.Remove(BlockedKey);
	TestFalse(TEXT("No replacement on a block without an owner"), API::TryApplyQuestSnapshot(Current.World, Saved, false));
	TestTrue(TEXT("Rejected load leaves the current attempt at 2/3"), A.Get(Current) == Live && Live->GetCurrentElements() == 2);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSharedRuleRegistration, "SimpleQuest.Ownership.CrossBoundary.SharedRule",
	QuestCompilePublicationTests::Flags)
bool FSharedRuleRegistration::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	const FString Prefix = FQuestTagComposer::PrereqRuleNamespace + UniqueName();
	FGameplayTag Output, Input, Other;
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
		{{Output, *Prefix}, {Input, *(Prefix + TEXT("_Input"))}, {Other, *(Prefix + TEXT("_Other"))}});
	FPlacementGraphs Layout;
	FCountingGraph Conflict;
	auto AddRule = [&](UQuestlineGraph& Graph, FGameplayTag Source)
	{
		auto* Rule = AddNode<UQuestlineNode_PrerequisiteRuleEntry>(*Graph.QuestlineEdGraph);
		Rule->SetGroupTag(Output);
		auto* Leaf = AddNode<UQuestlineNode_PrerequisiteFactTag>(*Graph.QuestlineEdGraph);
		Leaf->SetGroupTag(Source);
		return Wire(Leaf, TEXT("Exit"), Rule, TEXT("Enter"));
	};
	if (!AddRule(*Layout.Child.Graph, Input) || !Layout.Build(false)
		|| !AddRule(*Conflict.Source.Graph, Other) || !Conflict.Build()) return false;
	const auto Child = Layout.Child.Graph;
	const auto Parent = Layout.Left.Graph;
	const auto Nested = StepTag(*Parent, TEXT("Placement.First"));
	const auto Standalone = StepTag(*Child, TEXT("First"));
	for (bool ParentFirst : {false, true})
	{
		const FQuestWorld Game;
		API::StartQuestline(Game.World, ParentFirst ? Parent : Child);
		API::StartQuestline(Game.World, ParentFirst ? Child : Parent);
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		TestTrue(ParentFirst ? TEXT("Child can reuse the parent's rule") : TEXT("Parent can reuse the child's rule"),
			State->GetActiveObjectivePlacements(Standalone).Contains(Standalone) &&
			State->GetActiveObjectivePlacements(Standalone).Contains(Nested));
		TestNull(TEXT("A different definition cannot steal the same rule key"), Conflict.Start(Game));
		auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		Facts->AddFact(Other);
		TestFalse(TEXT("Rejected rule is never installed"), Facts->HasFact(Output));
		Facts->AddFact(Input);
		TestEqual(TEXT("The original source publishes exactly once"), Facts->GetFactValue(Output), 1);
		Facts->RemoveFact(Input);
		TestFalse(TEXT("The single original rule retracts its result"), Facts->HasFact(Output));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSignalRequestLifetime, "SimpleQuest.Ownership.CrossBoundary.SignalRequest",
	QuestCompilePublicationTests::Flags)
bool FQuestSignalRequestLifetime::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A;
	if (!A.Build()) return false;
	const FQuestWorld Game;
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const TStrongObjectPtr<UQuestEditingStartObserver> Listener(NewObject<UQuestEditingStartObserver>());
	Signals->SubscribeMessage(A.Tag, Listener.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	if (!A.Start(Game) || !TestTrue(TEXT("Original attempt issued a reply"), Listener->LastStarted.Cancellation.IsValid())) return false;
	const auto Retired = Listener->LastStarted;
	API::ResetQuestState(Game.World);
	auto* Current = A.Start(Game);
	if (!Current) return false;
	const auto Block = FQuestTagComposer::ResolveStateFactTag(A.Tag, EQuestStateLeaf::Blocked);
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto Post = [&](const TCHAR* Channel, const auto& Message)
	{
		USimpleCoreBlueprintLibrary::PublishMessage(Game.World, FGameplayTag::RequestGameplayTag(FName(Channel)), FInstancedStruct::Make<std::decay_t<decltype(Message)>>(Message));
	};
	Post(TEXT("SimpleQuest.Channel.BlockRequest"), FQuestBlockRequestEvent(A.Tag, EDeactivationSource::External, Retired));
	TestFalse(TEXT("A delayed request carrying a retired reply cannot block the replacement"), Facts->HasFact(Block));
	Post(TEXT("SimpleQuest.Channel.Deactivate"), FQuestDeactivateRequestEvent(A.Tag, EDeactivationSource::External, Retired));
	TestTrue(TEXT("An old cancel cannot retire the replacement"), A.Get(Game) == Current);
	API::ClearQuestBlocked(Game.World, A.Tag);
	// Upstream explicitly supports direct, unscoped commands through SimpleCore.
	Post(TEXT("SimpleQuest.Channel.BlockRequest"), FQuestBlockRequestEvent(A.Tag));
	TestTrue(TEXT("A fresh external block is still accepted"), Facts->HasFact(Block));
	Post(TEXT("SimpleQuest.Channel.ClearBlockRequest"), FQuestClearBlockRequestEvent(A.Tag));
	TestFalse(TEXT("A fresh external clear is still accepted"), Facts->HasFact(Block));
	Post(TEXT("SimpleQuest.Channel.Deactivate"), FQuestDeactivateRequestEvent(A.Tag, EDeactivationSource::External));
	TestNull(TEXT("A fresh external deactivation still works"), A.Get(Game));

	// A current reply must keep the request's attribution just like a fresh external command.
	API::ResetQuestState(Game.World);
	const TStrongObjectPtr<UQuestEditingStartObserver> Sender(NewObject<UQuestEditingStartObserver>());
	Signals->SubscribeMessage(A.Tag, Sender.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	Signals->SubscribeMessage(A.Tag, Sender.Get(), &UQuestEditingStartObserver::ObserveDeactivation, FSignalRoutingDefaults::ExactOnly);
	if (!A.Start(Game) || !TestTrue(TEXT("Current start issued a reply"), Sender->LastStarted.Cancellation.IsValid())) return false;
	auto Reply = Sender->LastStarted;
	Reply.OriginTag = Block;
	Post(TEXT("SimpleQuest.Channel.Deactivate"), FQuestDeactivateRequestEvent(A.Tag, EDeactivationSource::Internal, Reply));
	TestNull(TEXT("A current attributed cancellation still works"), A.Get(Game));
	TestTrue(TEXT("The subscriber sees the supplied source"), Sender->LastDeactivation.Source == EDeactivationSource::Internal);
	TestTrue(TEXT("The subscriber sees the supplied origin"), Sender->LastDeactivation.Payload.OriginTag == Reply.OriginTag);
	return !HasAnyErrors();
}

#endif

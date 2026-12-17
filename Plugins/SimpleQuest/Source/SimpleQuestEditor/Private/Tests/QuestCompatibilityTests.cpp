// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestCompatibilityListener.h"
#include "Tests/QuestPlacementFixture.h"
#include "Algo/Count.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Events/QuestDeactivateRequestEvent.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_VariableSet.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/ScopeExit.h"
#include "Nodes/Utility/QuestlineNode_AddFact.h"
#include "Serialization/CustomVersion.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "Quests/Types/PrereqLeafSubscription.h"
#include "Subsystems/SignalSubsystem.h"

namespace QuestCompatibility
{
using namespace QuestCompilePublicationTests;
using API = USimpleQuestBlueprintLibrary;

// Recreate the pre-order tagged property stream using the running engine's
// package format. Never depend on a map saved by a newer version of Unreal.
struct FOfferArchive : FObjectAndNameAsStringProxyArchive
{
	const bool bLegacy;
	FOfferArchive(FArchive& Inner, bool Legacy)
		: FObjectAndNameAsStringProxyArchive(Inner, false), bLegacy(Legacy) { ArNoDelta = true; }
	bool ShouldSkipProperty(const FProperty* Property) const override
	{
		return (bLegacy && Property->GetFName() == TEXT("SerializedOfferOrder"))
			|| FObjectAndNameAsStringProxyArchive::ShouldSkipProperty(Property);
	}
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestInstanceOffers, "SimpleQuest.Runtime.Contract.InstanceOffers", QuestCompilePublicationTests::Flags)
bool FQuestInstanceOffers::RunTest(const FString&)
{
	const auto A = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const auto B = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Reward.Experience"));
	const auto* Order = FindFProperty<FArrayProperty>(UQuestGiverComponent::StaticClass(), TEXT("SerializedOfferOrder"));
	if (!Order) return false;
	for (const auto& Expected : TArray<TArray<FGameplayTag>>{{A}, {B}, {}, {B, A}})
	{
		// The last instance was saved before the parent acquired B in the opposite order.
		const TArray<FGameplayTag> Defaults = Expected.Num() == 2 ? TArray<FGameplayTag>{A, B} : TArray<FGameplayTag>{A};
		auto* Source = NewObject<UQuestGiverComponent>();
		Source->SetQuestTagsToGive(FGameplayTagContainer::CreateFromArray(Expected));
		for (bool Legacy : {true, false})
		{
			TArray<uint8> Bytes;
			FMemoryWriter Writer(Bytes, true);
			FOfferArchive Save(Writer, Legacy);
			Source->Serialize(Save);
			auto* Loaded = NewObject<UQuestGiverComponent>();
			Loaded->SetQuestTagsToGive(FGameplayTagContainer::CreateFromArray(Defaults));
			FMemoryReader Reader(Bytes, true);
			FOfferArchive Load(Reader, Legacy);
			// Keep every engine custom version. Only the offer format was absent on dev.
			FCustomVersionContainer Versions;
			for (const auto& V : Save.GetCustomVersions().GetAllVersions())
			{
				if (!Legacy || V.GetFriendlyName() != TEXT("SimpleQuest.OfferOrder"))
					Versions.SetVersion(V.Key, V.Version, V.GetFriendlyName());
			}
			Load.SetCustomVersions(Versions);
			Loaded->Serialize(Load);
			if (!TestTrue(TEXT("Complete component archive"), !Load.IsError() && Reader.AtEnd())) return false;
			TestTrue(TEXT("The loaded instance owns its order, including explicit empty"), Loaded->GetOfferOrder() == Expected);

			// Construction replaces a component with the template and reapplies editable properties only.
			auto* Rebuilt = NewObject<UQuestGiverComponent>();
			Rebuilt->SetQuestTagsToGive(FGameplayTagContainer::CreateFromArray(Defaults));
			Order->CopyCompleteValue_InContainer(Rebuilt, Loaded);
			Rebuilt->PostApplyToComponent();
			TestTrue(TEXT("The reconstructed index follows the instance override"), Rebuilt->GetOfferOrder() == Expected);
			Source = Rebuilt;
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestLegacyPlacementOwner, "SimpleQuest.Runtime.Contract.LegacyPlacementOwner", QuestCompilePublicationTests::Flags)
bool FQuestLegacyPlacementOwner::RunTest(const FString&)
{
	const FString ID = UniqueName();
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Parent(*(TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/QL_CompileFixture")));
	Parent.Graph->SetQuestlineID(UniqueName());
	Child.Graph->SetQuestlineID(ID);
	auto* Inner = Child.Graph->QuestlineEdGraph.Get();
	TArray<UQuestlineNode_Step*> Steps;
	Inner->GetNodesOfClass(Steps);
	for (auto* Step : Steps) Inner->RemoveNode(Step);
	auto* Fact = AddNode<UQuestlineNode_AddFact>(*Inner);
	Fact->Facts.AddTag(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")));
	auto* Outer = Parent.Graph->QuestlineEdGraph.Get();
	auto* Link = AddNode<UQuestlineNode_LinkedQuestline>(*Outer);
	Link->NodeLabel = INVTEXT("Placement");
	Link->LinkedGraph = Child.Graph;
	if (!Wire(EntryOf(*Inner), TEXT("Entered"), Fact, TEXT("Enter"))
		|| !Wire(EntryOf(*Outer), TEXT("Entered"), Link, TEXT("Activate"))) return false;
	for (auto* Graph : {Child.Graph, Parent.Graph}) AssignMissingPlacementIds(*Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Parent.Graph)) return false;

	// An upstream publication included placement identities and compiled GUIDs but no owner paths.
	const auto* Owners = FindFProperty<FMapProperty>(UQuestlineGraph::StaticClass(), TEXT("CompiledPlacementOwners"));
	if (!Owners) return false;
	Owners->ClearValue_InContainer(Parent.Graph);
	Parent.Package->SetDirtyFlag(false);
	FAssetRegistryModule::AssetCreated(Parent.Graph);
	ON_SCOPE_EXIT { FAssetRegistryModule::AssetDeleted(Parent.Graph); };
	const auto Data = FAssetRegistryModule::GetRegistry().GetAssetByObjectPath(FSoftObjectPath(Parent.Graph));
	if (!TestTrue(TEXT("Only legacy placement evidence is available"), Data.IsValid()
		&& !Data.GetTagValueRef<FString>(TEXT("CompiledPlacementIdentities")).IsEmpty()
		&& Data.GetTagValueRef<FString>(TEXT("CompiledPlacementOwners")).IsEmpty())) return false;

	TestTrue(TEXT("AddFact alone proves the original child's placement"), Compiler.Compile(Child.Graph));
	TestTrue(TEXT("The parent can republish that child"), Compiler.Compile(Parent.Graph));

	QuestTestFixtures::FCompileFixture Other(*(TEXT("/Temp/") + UniqueName()));
	Other.Graph->SetQuestlineID(ID);
	AssignMissingPlacementIds(*Other.Graph);
	AddExpectedError(TEXT("is already used by"), EAutomationExpectedErrorFlags::Contains, 1);
	TestFalse(TEXT("A different asset cannot claim the embedded identity"), Compiler.Compile(Other.Graph));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestInheritedSubscription, "SimpleQuest.Runtime.Contract.InheritedSubscription", QuestCompilePublicationTests::Flags)
bool FQuestInheritedSubscription::RunTest(const FString&)
{
	using namespace FPrereqLeafSubscription;
	using FBase = UQuestEditingStartObserver;
	using FListener = UQuestInheritedLeafListener;
	const FQuestWorld Game;
	const auto Fact = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	FPrerequisiteExpression Expr;
	Expr.RootIndex = Expr.AddFactLeaf(Fact);
	for (bool Bound : {false, true})
	{
		for (bool Both : {false, true})
		{
			TStrongObjectPtr<FListener> Listener(NewObject<FListener>(Game.World));
			bool Received = false;
			Listener->FirstStart = [&] { Received = true; };
			TMap<FGameplayTag, FPrereqLeafHandles> Handles;
			if (Bound && Both)
				SubscribeLeavesForReevaluation(Expr, Listener.Get(), &FListener::BoundAdded, &FListener::BoundRemoved,
					&FListener::BoundResolution, &FListener::BoundEntry, Handles, {});
			else if (Bound)
				SubscribeLeavesForReevaluation(Expr, Listener.Get(), &FListener::BoundAdded,
					&FListener::BoundResolution, &FListener::BoundEntry, Handles, {});
			else if (Both)
				SubscribeLeavesForReevaluation<FListener>(Expr, Listener.Get(), &FBase::ObserveFact, &FBase::ObserveFactRemoved,
					&FBase::ObserveResolution, &FListener::ObserveEntry, Handles);
			else
				SubscribeLeavesForReevaluation<FListener>(Expr, Listener.Get(), &FBase::ObserveFact,
					&FBase::ObserveResolution, &FListener::ObserveEntry, Handles);
			auto* State = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
			State->AddFact(Fact);
			TestTrue(Bound ? TEXT("Default payload reached the handler") : TEXT("Inherited add handler"), Received);
			Received = false;
			Listener->FirstStart = [&] { Received = true; };
			State->RemoveFact(Fact);
			TestEqual(TEXT("Only the symmetric overload listens to removal"), Received, Both);
			UnsubscribeAll(Game.Instance->GetSubsystem<USignalSubsystem>(), Handles);
			Listener->FirstStart = nullptr;
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestMovedObjective, "SimpleQuest.Runtime.Contract.MovedObjective", QuestCompilePublicationTests::Flags)
bool FQuestMovedObjective::RunTest(const FString&)
{
	const FString Name = TEXT("Counter_") + UniqueName();
	auto* BP = FKismetEditorUtilities::CreateBlueprint(UCountingQuestObjective::StaticClass(),
		CreatePackage(*(TEXT("/Temp/") + Name)), FName(*Name), BPTYPE_Normal,
		UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass());
	if (!BP || !BP->GeneratedClass) return false;
	FCountingGraph Graph;
	if (!Graph.Build(TSubclassOf<UCountingQuestObjective>(BP->GeneratedClass.Get()))) return false;
	FSimpleQuestSaveSnapshot Saved;
	{
		const FQuestWorld Game;
		auto* Objective = Graph.Start(Game);
		if (!Objective) return false;
		Objective->SetCurrentElements(2);
		if (API::TryCaptureWithoutAdvancing(Game.World, Saved) != EQuestSnapshotCaptureResult::Captured) return false;
	}
	TArray<uint8> Bytes;
	auto* SaveGame = NewObject<UQuestCompatibilitySave>();
	SaveGame->Snapshot = Saved;
	if (!UGameplayStatics::SaveGameToMemory(SaveGame, Bytes)) return false;
	const FSoftClassPath Old(BP->GeneratedClass.Get());
	auto* Package = CreatePackage(*(TEXT("/Temp/") + UniqueName()));
	if (!BP->Rename(nullptr, Package, REN_DoNotDirty)) return false;
	auto* Moved = BP->GeneratedClass.Get();
	if (!TestTrue(TEXT("The old generated class redirects to the new location"),
	    Old != FSoftClassPath(Moved) && Old.ResolveObject() == Moved)) return false;
	TArray<UQuestlineNode_Step*> Steps;
	Graph.Source.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	for (auto* Step : Steps)
		if (Step->QuestGuid == Graph.Identity) Step->ObjectiveClass = TSubclassOf<UCountingQuestObjective>(Moved);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Graph.Source.Graph)) return false;
	const FQuestWorld Reader;
	auto Incompatible = Saved;
	for (auto& Pair : Incompatible.RequiredPlacements) Pair.Value.ObjectiveClass = FSoftClassPath(UCountingQuestObjective::StaticClass());
	TestFalse(TEXT("The base class is still a different type"), API::TryApplyQuestSnapshot(Reader.World, Incompatible));
	TStrongObjectPtr<UQuestCompatibilitySave> Loaded(Cast<UQuestCompatibilitySave>(UGameplayStatics::LoadGameFromMemory(Bytes)));
	if (!Loaded.IsValid()) return false;
	for (const auto* Input : {&Saved, &Loaded->Snapshot})
	{
		if (!RestoreChecked(*this, Reader.World, *Input)) return false;
		auto* Objective = Graph.Get(Reader);
		TestTrue(TEXT("The same BP class resumed its progress"), Objective && Objective->GetClass() == Moved &&
			Objective->GetCurrentElements() == 2);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestAttributedCancellation, "SimpleQuest.Runtime.Contract.AttributedCancellation", QuestCompilePublicationTests::Flags)
bool FQuestAttributedCancellation::RunTest(const FString&)
{
	FPlacementGraphs Layout;
	if (!Layout.Build(false)) return false;
	const auto A = StepTag(*Layout.Child.Graph, TEXT("First"));
	const auto B = StepTag(*Layout.Left.Graph, TEXT("Placement.First"));
	for (bool Raw : {false, true})
	{
		const FQuestWorld Game;
		auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
		const auto Send = [&](FGameplayTag Target, const FQuestEventPayload& Context)
		{
			if (Raw) Signals->PublishMessage(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.Deactivate")),
				FQuestDeactivateRequestEvent(Target, EDeactivationSource::External, Context));
			else API::DeactivateQuest(Game.World, Target, Context);
		};
		const auto Active = [&](FGameplayTag Tag) { return API::GetActiveObjectiveForTag(Game.World, Tag); };
		API::StartQuestline(Game.World, Layout.Left.Graph);
		if (!TestNotNull(TEXT("B is running before A starts"), Active(B))) return false;
		TStrongObjectPtr<UQuestEditingStartObserver> Sink(NewObject<UQuestEditingStartObserver>());
		Signals->SubscribeMessage(B, Sink.Get(), &UQuestEditingStartObserver::ObserveDeactivation, FSignalRoutingDefaults::ExactOnly);
		const auto Handle = Signals->SubscribeMessage(A, Sink.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
		Sink->FirstStart = [&]
		{
			FQuestEventPayload Origin = Sink->LastStarted;
			Origin.OriginTag = A;
			Send(B, Origin);
		};
		API::StartQuestline(Game.World, Layout.Child.Graph);
		auto Ticket = Sink->LastStarted;
		TestTrue(TEXT("A issued one cancellation"), Sink->Starts == 1 && Ticket.Cancellation.IsValid());
		TestTrue(TEXT("Only B was stopped by A"), Active(A) && !Active(B));
		TestTrue(TEXT("B's interruption keeps A's attribution"), Sink->LastDeactivation.Payload.OriginTag == A);

		// B remains registered and aliases A. A's own reply must still address A exactly.
		Send(A, Ticket);
		TestNull(TEXT("The addressed reply still stops A"), Active(A));
		TestFalse(TEXT("A's ticket cannot be spent twice"), Manager->SubmitReply(Ticket.Cancellation));
		API::ResetQuestState(Game.World);
		Sink->LastStarted = {};
		API::StartQuestline(Game.World, Layout.Child.Graph);
		const auto Retired = Sink->LastStarted;
		Signals->UnsubscribeMessage(A, Handle);
		if (!TestTrue(TEXT("Reset scenario starts with a fresh ticket"), Retired.Cancellation.IsValid())) return false;
		API::ResetQuestState(Game.World);
		API::StartQuestline(Game.World, Layout.Left.Graph);
		auto* Current = Active(B);
		Send(B, Retired);
		TestTrue(TEXT("A stale origin cannot stop a replacement"), Current && Active(B) == Current);
		TestFalse(TEXT("Reset revokes the still unused reply"), Manager->SubmitReply(Retired.Cancellation));
	}

	// A save is a read of the same run. A refused reply is still usable once it finishes.
	{
		const FQuestWorld Game;
		FCountingGraph Graph;
		if (!Graph.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
		auto* Probe = Cast<UQuestEditingObjectiveProbe>(Graph.Start(Game));
		if (!Probe) return false;
		auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
		const auto Ticket = Manager->PrepareCancellation(Graph.Tag);
		bool Attempted = false;
		Probe->OnCapture = [&]
		{
			Attempted = true;
			TestFalse(TEXT("No cancellation during capture"), Manager->SubmitReply(Ticket));
		};
		FSimpleQuestSaveSnapshot Saved;
		const auto Result = API::TryCaptureWithoutAdvancing(Game.World, Saved);
		Probe->OnCapture = nullptr;
		if (!TestTrue(TEXT("The save read the original run"), Attempted && Result == EQuestSnapshotCaptureResult::Captured &&
		    Ticket.IsValid() && Graph.Get(Game) == Probe)) return false;
		TestTrue(TEXT("Only an admitted reply spends the ticket"), Manager->SubmitReply(Ticket));
		TestNull(TEXT("Retry stopped the same objective"), Graph.Get(Game));
		TestFalse(TEXT("No replay after success"), Manager->SubmitReply(Ticket));
	}

	// A copied public request may be forwarded to another destination.
	// The inactive second step has no outgoing cancellation effects.
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		if (!Graph.Build() || !Graph.Start(Game)) return false;
		const auto Channel = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.Deactivate"));
		const auto Inactive = StepTag(*Graph.Source.Graph, TEXT("Second"));
		auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		TStrongObjectPtr<UQuestCompatibilityListener> Sink(NewObject<UQuestCompatibilityListener>());
		int32 Relayed = 0;
		Sink->Forward = [&](const FQuestDeactivateRequestEvent& Event)
		{
			if (Event.GetQuestTag() != Inactive || Relayed) return;
			++Relayed;
			auto Copy = Event;
			Copy.QuestTag = Graph.Tag;
			Signals->PublishMessage(Channel, Copy);
		};
		Signals->SubscribeMessage(Channel, Sink.Get(), &UQuestCompatibilityListener::Receive, FSignalRoutingDefaults::ExactOnly);
		API::DeactivateQuest(Game.World, Inactive);
		TestTrue(TEXT("The public address on a relayed request is authoritative"), Relayed == 1 && !Graph.Get(Game));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestReentrantCatchUp, "SimpleQuest.Runtime.Contract.ObserverRefresh", QuestCompilePublicationTests::Flags)
bool FQuestReentrantCatchUp::RunTest(const FString&)
{
	FCountingGraph A, B;
	if (!A.Build() || !B.Build()) return false;
	enum class EAction { Block, Interrupt, Refresh };
	for (auto Action : {EAction::Block, EAction::Interrupt, EAction::Refresh})
	{
		const FQuestWorld Game;
		if (!A.Start(Game)) return false;
		AActor* Owner = Game.World->SpawnActor<AActor>();
		auto* Observer = NewObject<UQuestObserverComponent>(Owner);
		FObservedQuestEventSettings Settings;
		Settings.bObserveDeactivated = Settings.bObserveActivated = Settings.bObserveBlocked = Settings.bObserveStarted = true;
		Settings.Routing = FSignalRoutingDefaults::ExactOnly;
		Observer->AddObservedTag(A.Tag, Settings);
		Settings.bObserveActivated = false;
		if (Action == EAction::Refresh) Observer->AddObservedTag(B.Tag, Settings);
		TStrongObjectPtr<UQuestCompatibilityListener> Sink(NewObject<UQuestCompatibilityListener>());
		Sink->OnFirstActivation = [&]
		{
			if (Action == EAction::Refresh)
			{
				B.Start(Game);
				Observer->AddObservedTag(B.Tag, Settings);
			}
			else API::SetQuestBlocked(Game.World, A.Tag, {}, Action == EAction::Interrupt);
		};
		Observer->OnQuestActivated.AddDynamic(Sink.Get(), &UQuestCompatibilityListener::OnActivation);
		Observer->OnQuestStarted.AddDynamic(Sink.Get(), &UQuestCompatibilityListener::OnStart);
		Observer->OnAnyQuestEvent.AddDynamic(Sink.Get(), &UQuestCompatibilityListener::OnReport);
		Owner->AddInstanceComponent(Observer);
		Observer->RegisterComponent();
		if (!Observer->HasBeenInitialized()) static_cast<UActorComponent*>(Observer)->InitializeComponent();
		if (!Owner->HasActorBegunPlay()) Owner->DispatchBeginPlay();
		Game.World->GetTimerManager().Tick(0.01f);
		const auto* Property = FindFProperty<FStructProperty>(Observer->GetClass(), TEXT("ActiveQuestTags"));
		if (!Property || !TestFalse(TEXT("The Activated handler ran"), !!Sink->OnFirstActivation)) return false;
		const auto& Projected = *Property->ContainerPtrToValuePtr<FGameplayTagContainer>(Observer);
		const bool Live = Action != EAction::Interrupt;
		TestTrue(TEXT("A and the observer agree"), (A.Get(Game) != nullptr) == Live && Projected.HasTagExact(A.Tag) == Live);
		if (Action == EAction::Refresh)
			TestTrue(TEXT("Active B survives refresh"), B.Get(Game) && Projected.HasTagExact(B.Tag));
		for (const auto& Events : {Sink->Started, Sink->Aggregate})
		{
			TestEqual(TEXT("Started for A on each pin"), int32(Algo::Count(Events, A.Tag)), Live ? 1 : 0);
			if (Action == EAction::Refresh)
			{
				TestEqual(TEXT("One live B and one catch-up for its replacement subscription"), int32(Algo::Count(Events, B.Tag)), 2);
			}
		}
	}
	return !HasAnyErrors();
}

// Use real K2 Set variable nodes and the native property path. Calling SetCurrentElements
// would test a different operation that deliberately publishes a progress event.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCounterSnapshot, "SimpleQuest.Runtime.Contract.CounterSnapshot", QuestCompilePublicationTests::Flags)
bool FQuestCounterSnapshot::RunTest(const FString&)
{
	using K2 = UEdGraphSchema_K2;
	for (FName Field : {FName(TEXT("CurrentElements")), FName(TEXT("MaxElements"))})
	{
		const auto* Property = FindFProperty<FIntProperty>(UCountingQuestObjective::StaticClass(), Field);
		const FString AssetName = TEXT("Counter_") + UniqueName();
		const FName Write(TEXT("WriteCounter"));
		auto* BP = FKismetEditorUtilities::CreateBlueprint(UCountingQuestObjective::StaticClass(),
			CreatePackage(*(TEXT("/Temp/") + AssetName)), FName(*AssetName), BPTYPE_Normal,
			UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass());
		if (!BP || !Property) return false;
		auto* Body = FBlueprintEditorUtils::CreateNewGraph(BP, Write, UEdGraph::StaticClass(), K2::StaticClass());
		FBlueprintEditorUtils::AddFunctionGraph<UClass>(BP, Body, true, nullptr);
		TArray<UK2Node_FunctionEntry*> Entries;
		Body->GetNodesOfClass(Entries);
		FGraphNodeCreator<UK2Node_VariableSet> Creator(*Body);
		auto* Set = Creator.CreateNode();
		Set->VariableReference.SetSelfMember(Field);
		Creator.Finalize();
		auto* Value = Set->FindPin(Field, EGPD_Input);
		if (Entries.Num() != 1 || !Value) return false;
		Value->DefaultValue = TEXT("2");
		Entries[0]->FindPinChecked(K2::PN_Then)->MakeLinkTo(Set->GetExecPin());
		FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
		FKismetEditorUtilities::CompileBlueprint(BP);
		if (!TestTrue(TEXT("Existing variable assignment compiles"), BP->Status != BS_Error)) return false;

		FCountingGraph Graph;
		if (!Graph.Build(TSubclassOf<UCountingQuestObjective>(BP->GeneratedClass.Get()))) return false;
		// A direct notification can arrive after a global listener replaced the quest.
		// Use the same compiled Set node in both the retired and the writable paths.
		{
			const FQuestWorld Game;
			TStrongObjectPtr<UCountingQuestObjective> Old(Graph.Start(Game));
			if (!Old.IsValid()) return false;
			TStrongObjectPtr<UQuestEditingProgressObserver> Sink(NewObject<UQuestEditingProgressObserver>());
			auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
			Signals->SubscribeMessage(Graph.Tag, Sink.Get(), &UQuestEditingProgressObserver::Observe, FSignalRoutingDefaults::ExactOnly);
			Sink->Watch(*Old.Get());
			Sink->OnProgress = [&]
			{
				API::ResetQuestState(Game.World);
				Graph.Start(Game);
			};
			bool Attempted = false;
			Sink->OnDirect = [&]
			{
				auto* Current = Graph.Get(Game);
				if (!Current || Current == Old.Get() || !Old->IsReleased() || !Current->FindFunction(Write)) return;
				Attempted = true;
				Current->ProcessEvent(Current->FindFunctionChecked(Write), nullptr);
				TestEqual(*Field.ToString(), Property->GetPropertyValue_InContainer(Current), Field == TEXT("CurrentElements") ? 0 : 3);
			};
			Old->SetCurrentElements(1);
			Sink->OnProgress = nullptr;
			Sink->OnDirect = nullptr;
			if (!TestTrue(TEXT("Retired listener attempted the write once"), Attempted && Sink->DirectProgress == 1)) return false;
			FSimpleQuestSaveSnapshot Saved;
			if (API::TryCaptureWithoutAdvancing(Game.World, Saved) != EQuestSnapshotCaptureResult::Captured ||
				Saved.ObjectiveStates.Num() != 1) return false;
			const auto& Clean = Saved.ObjectiveStates.CreateConstIterator().Value();
			TestTrue(TEXT("A fresh snapshot only contains the new run's progress"), Clean.CurrentElements == 0 && Clean.MaxElements == 3);
		}
		for (bool Blueprint : {true, false})
		{
			const FQuestWorld Game;
			auto* Counter = Graph.Start(Game);
			if (!Counter || !Counter->FindFunction(Write)) return false;
			auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
			TStrongObjectPtr<UQuestEditingProgressObserver> Events(NewObject<UQuestEditingProgressObserver>());
			Events->Watch(*Counter);
			const auto Capture = [&](bool Mutate)
			{
				const int32 Before = Property->GetPropertyValue_InContainer(Counter);
				return Manager->TryPrepareSave([&](FSimpleQuestSaveSnapshot&& Snapshot)
				{
					if (Snapshot.ObjectiveStates.Num() != 1) return false;
					const auto& State = Snapshot.ObjectiveStates.CreateConstIterator().Value();
					TestEqual(TEXT("Read the live value before the callback"), Field == TEXT("CurrentElements")
						? State.CurrentElements : State.MaxElements, Before);
					if (Mutate)
					{
						if (Blueprint) Counter->ProcessEvent(Counter->FindFunctionChecked(Write), nullptr);
						else Property->SetPropertyValue_InContainer(Counter, 2);
					}
					return true;
				});
			};
			TestTrue(TEXT("Start with a different value"), Property->GetPropertyValue_InContainer(Counter) != 2);
			TestTrue(TEXT("Changed counter invalidates the snapshot"), Capture(true) == EQuestSnapshotCaptureResult::Busy);
			TestEqual(TEXT("Assignment was applied"), Property->GetPropertyValue_InContainer(Counter), 2);
			TestTrue(TEXT("Clean retry captures the new value"), Capture(false) == EQuestSnapshotCaptureResult::Captured);
			TestTrue(TEXT("Assignment stays silent"), Graph.Get(Game) == Counter && !Events->DirectProgress && !Events->Satisfied);
		}
	}
	return !HasAnyErrors();
}
}
#endif

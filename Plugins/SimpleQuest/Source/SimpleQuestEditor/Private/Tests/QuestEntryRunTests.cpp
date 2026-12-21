// SPDX-License-Identifier: MIT
#if WITH_DEV_AUTOMATION_TESTS

#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "Engine/GameInstance.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Quests/Quest.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Tests/QuestPlacementFixture.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntryRunCancellation, "SimpleQuest.Compile.EntryRunCancellation",
    QuestCompilePublicationTests::Flags)

bool FEntryRunCancellation::RunTest(const FString&)
{
    using namespace QuestCompilePublicationTests;
    using API = USimpleQuestBlueprintLibrary;
    QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
    auto* Graph = Source.Graph;
    Graph->SetQuestlineID(UniqueName());
    auto* Quest = AddNode<UQuestlineNode_Quest>(*Graph->QuestlineEdGraph);
    Quest->NodeLabel = FText::FromString(TEXT("Delivery"));
    auto* Canvas = Quest->GetInnerGraph();
    if (!TestNotNull(TEXT("Delivery graph"), Canvas)) return false;
    auto* Current = AddNode<UQuestlineNode_Step>(*Canvas);
    auto* Next = AddNode<UQuestlineNode_Step>(*Canvas);
    Current->NodeLabel = FText::FromString(TEXT("Carry"));
    Next->NodeLabel = FText::FromString(TEXT("Unload"));
    Current->ObjectiveClass = UCountingQuestObjective::StaticClass();
    Next->ObjectiveClass = UCountingQuestObjective::StaticClass();
    Current->bShowDeactivationPins = true;
    Current->RefreshPinsFromData();
    if (!TestTrue(TEXT("A single Entry cancels Carry and starts Unload"),
        Wire(StartFirst(*Graph), TEXT("Any Outcome"), Quest, TEXT("Activate"))
        && Wire(EntryOf(*Canvas), TEXT("Entered"), Current, TEXT("Deactivate"))
        && Wire(EntryOf(*Canvas), TEXT("Entered"), Next, TEXT("Activate")))) return false;
    SetReplay(*Graph, true);
    auto* Parked = AddNode<UQuestlineNode_Step>(*Graph->QuestlineEdGraph);
    Parked->NodeLabel = FText::FromString(TEXT("Parked"));
    Parked->ObjectiveClass = UCountingQuestObjective::StaticClass();
    Parked->EnsureDeactivationPinsForAutowire();
    if (!TestTrue(TEXT("The root entry can stop a previously started step"),
        Wire(EntryOf(*Graph->QuestlineEdGraph), TEXT("Entered"), Parked, TEXT("Deactivate")))) return false;
    FQuestlineGraphCompiler Compiler;
    if (!TestTrue(TEXT("Compile the two authored destinations"), Compiler.Compile(Graph))) return false;
    const auto Container = StepTag(*Graph, TEXT("Delivery"));
    const auto From = StepTag(*Graph, TEXT("Delivery.Carry"));
    const auto To = StepTag(*Graph, TEXT("Delivery.Unload"));
    const auto* Compiled = Cast<UQuest>(Graph->GetCompiledNodes().FindRef(Container.GetTagName()));
    if (!TestTrue(TEXT("The compiler keeps both directions and the exact placement"),
        Compiled && From.IsValid() && To.IsValid() &&
        Compiled->GetEntryDeactivateTags().Contains(From.GetTagName()) &&
        Compiled->GetEntryStepTags().Contains(To.GetTagName()))) return false;

    for (bool bCancel : {false, true})
    {
        const FQuestWorld Game;
        auto* Bus = Game.Instance->GetSubsystem<USignalSubsystem>();
        const auto ParkedTag = StepTag(*Graph, TEXT("Parked"));
        TStrongObjectPtr<UQuestEditingStartObserver> Root(NewObject<UQuestEditingStartObserver>());
        bool bActivated = false;
        Root->FirstStart = [&] {
            API::ActivateQuest(Game.World, ParkedTag);
            bActivated = API::GetActiveObjectiveForTag(Game.World, ParkedTag) != nullptr;
        };
        Bus->SubscribeMessage(Graph->GetIdentityTag(), Root.Get(), &UQuestEditingStartObserver::Observe);
        API::StartQuestline(Game.World, Graph);
        TestTrue(TEXT("The start handler activated Parked"), bActivated);
        TestNull(TEXT("Root Entry deactivated Parked"), API::GetActiveObjectiveForTag(Game.World, ParkedTag));
        API::ActivateQuest(Game.World, From);
        if (!TestNotNull(TEXT("Carry starts before entering Delivery"),
            API::GetActiveObjectiveForTag(Game.World, From))) return false;
        int32 Deactivations = 0;
        TStrongObjectPtr<UQuestEditingStartObserver> Stop(NewObject<UQuestEditingStartObserver>());
        TStrongObjectPtr<UQuestEditingStartObserver> Started(NewObject<UQuestEditingStartObserver>());
        Stop->FirstStart = [&] {
            ++Deactivations;
            if (bCancel) API::EndQuestlineRun(Game.World, Graph);
        };
        Bus->SubscribeMessage(From, Stop.Get(), &UQuestEditingStartObserver::CancelAtDeactivation);
        Bus->SubscribeMessage(To, Started.Get(), &UQuestEditingStartObserver::Observe);
        API::ActivateQuest(Game.World, Container);
        TestEqual(TEXT("Carry was deactivated"), Deactivations, 1);
        TestEqual(TEXT("Only an uninterrupted Entry publishes Unload.Started"), Started->Starts, bCancel ? 0 : 1);
        TestEqual(TEXT("A retired Entry cannot start Unload"),
            API::GetActiveObjectiveForTag(Game.World, To) != nullptr, !bCancel);
        if (bCancel)
        {
            API::StartQuestline(Game.World, Graph);
            API::ActivateQuest(Game.World, From);
            if (!TestNotNull(TEXT("Replay starts Carry in the same world"),
                API::GetActiveObjectiveForTag(Game.World, From))) return false;
            API::ActivateQuest(Game.World, Container);
            TestNull(TEXT("Replay stops Carry"), API::GetActiveObjectiveForTag(Game.World, From));
            TestNotNull(TEXT("Replay can reach Unload"), API::GetActiveObjectiveForTag(Game.World, To));
            TestEqual(TEXT("Only the new run publishes Started"), Started->Starts, 1);
        }
    }
    return true;
}

#endif

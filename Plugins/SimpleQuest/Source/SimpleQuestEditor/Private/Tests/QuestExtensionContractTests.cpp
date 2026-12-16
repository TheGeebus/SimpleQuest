// SPDX-License-Identifier: MIT
#include "QuestExtensionListener.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Engine/GameInstance.h"
#include "Misc/AutomationTest.h"
#include "Utilities/ScopedFixtureGameplayTags.h"

// Keep this client buildable as a separate module on the original public headers.
namespace QuestExtensionContract
{
    constexpr auto Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
    struct FFixture
    {
        FGameplayTag Root, Child;
        FScopedFixtureGameplayTags Tags{TEXT("SimpleQuest"), TEXT("SimpleQuest"),
            {{Root, TEXT("SimpleQuest.TestExtension")}, {Child, TEXT("SimpleQuest.TestExtension.Fact")}}};
        TStrongObjectPtr<UGameInstance> Instance{NewObject<UGameInstance>()};
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestDefaultExtensionContract, "SimpleQuest.Extension.ActivationDefault", QuestExtensionContract::Flags)
bool FQuestDefaultExtensionContract::RunTest(const FString&)
{
    TestFalse(TEXT("An extension opts into removal explicitly"), GetDefault<UQuestExtensionListener>()->ListensForRemoval());
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestChannelSnapshotContract, "SimpleQuest.Extension.ChannelSnapshot", QuestExtensionContract::Flags)
bool FQuestChannelSnapshotContract::RunTest(const FString&)
{
    using L = UQuestExtensionListener;
    QuestExtensionContract::FFixture F;
    for (bool Dynamic : {false, true})
    for (int Removal = 0; Removal < 4; ++Removal)
    {
        auto* Bus = NewObject<USignalSubsystem>(F.Instance.Get());
        auto* First = NewObject<L>(F.Instance.Get());
        auto* Second = NewObject<L>(F.Instance.Get());
        auto* Parent = NewObject<L>(F.Instance.Get());
        auto* Later = NewObject<L>(F.Instance.Get());
        auto* StaleParent = NewObject<L>(F.Instance.Get());
        auto Listen = [&](FGameplayTag Channel, L* Target)
        {
            if (!Dynamic) return Bus->SubscribeMessage(Channel, Target, &L::Receive);
            FOnSignalReceived Delegate;
            Delegate.BindDynamic(Target, &L::ReceiveDynamic);
            return Bus->SubscribeMessageDynamic(Channel, Delegate);
        };
        FString Trace;
        const FWorldStateFactAddedEvent Event(F.Child);
        Listen(F.Child, First);
        const auto Handle = Listen(F.Child, Second);
        Listen(F.Root, StaleParent);
        Second->Callback = [&] { Trace += TEXT("B"); };
        Parent->Callback = [&] { Trace += TEXT("P"); };
        StaleParent->Callback = [&] { Trace += TEXT("S"); };
        Later->Callback = [&] { Trace += TEXT("L"); };
        bool Changed = false;
        First->Callback = [&]
        {
            Trace += TEXT("A");
            if (Changed) return;
            Changed = true;
            if (Removal == 0) Bus->UnsubscribeListener(Second);
            else if (Removal == 1) Bus->UnsubscribeFromChannel(F.Child, Second);
            else if (Removal == 2) Bus->UnsubscribeMessage(F.Child, Handle);
            else Second->MarkAsGarbage();
            Bus->UnsubscribeListener(StaleParent);
            Listen(F.Root, Parent);
            Listen(F.Child, Later);
            Trace += TEXT("[");
            Bus->PublishMessage(F.Child, Event);
            Trace += TEXT("]");
        };
        Bus->PublishMessage(F.Child, Event);
        Trace += TEXT("/");
        Bus->PublishMessage(F.Child, Event);
        AddInfo(FString::Printf(TEXT("dynamic=%d removal=%d trace=%s"), Dynamic, Removal, *Trace));
        TestEqual(TEXT("Freeze each visited channel, including nested publications"), Trace,
            FString(Removal == 3 ? TEXT("A[ALP]P/ALP") : TEXT("A[ALP]BP/ALP")));
    }
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRestoreMapContract, "SimpleQuest.Extension.RestoreMap", QuestExtensionContract::Flags)
bool FQuestRestoreMapContract::RunTest(const FString&)
{
    QuestExtensionContract::FFixture F;
    auto* State = NewObject<UWorldStateSubsystem>(F.Instance.Get());
    const TMap<FGameplayTag, int32> Initial{{F.Child, 3}};
    State->RestoreFacts(Initial);
    const auto Saved = State->GetAllFacts();
    State->RestoreFacts({{F.Root, 1}});
    int Notices = 0;
    const auto Watch = State->OnAnyFactChanged.AddLambda([&]
    {
        ++Notices;
        TestTrue(TEXT("Observers see the replacement in full"), Notices == 1
            ? State->GetAllFacts().OrderIndependentCompareEqual(Initial) : State->GetAllFacts().IsEmpty());
    });
    State->RestoreFacts(Saved);
    TestEqual(TEXT("A round trip preserves counts"), State->GetFactValue(F.Child), 3);
    State->RestoreFacts({});
    State->OnAnyFactChanged.Remove(Watch);
    TestTrue(TEXT("An empty snapshot clears the map"), State->GetAllFacts().IsEmpty());
    TestEqual(TEXT("One change notification per bulk replacement"), Notices, 2);
    return !HasAnyErrors();
}
#endif

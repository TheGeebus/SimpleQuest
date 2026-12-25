// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "K2Nodes/K2Node_ObserveQuestLifecycle.h"

#include "BlueprintActionDatabaseRegistrar.h"
#include "BlueprintAsync/QuestLifecycleObserver.h"
#include "BlueprintFunctionNodeSpawner.h"
#include "BlueprintNodeSpawner.h"
#include "K2Node_AssignmentStatement.h"
#include "K2Node_CallFunction.h"
#include "K2Node_TemporaryVariable.h"
#include "KismetCompiler.h"
#include "SimpleQuestLog.h"
#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "Quests/Types/QuestObjectiveTriggerContext.h"
#include "Settings/SimpleQuestSettings.h"
#include "UObject/WeakObjectPtr.h"


void UK2Node_ObserveQuestLifecycle::AllocateDefaultPins()
{
    Super::AllocateDefaultPins();

    // Defensive: ensure the OutcomeTag data pin exists. Some UE 5.6 paths drop unique-to-one-delegate
    // params during the unified pin pass.
    if (bExposeOnCompleted && !FindPin(TEXT("OutcomeTag")))
    {
        FCreatePinParams PinParams;
        UEdGraphPin* OutcomePin = CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Struct,
            FGameplayTag::StaticStruct(), TEXT("OutcomeTag"), PinParams);
        if (OutcomePin)
        {
            OutcomePin->PinFriendlyName = NSLOCTEXT("SimpleQuestEditor", "OutcomeTagLabel", "Outcome Tag");
        }
    }
    
    // Defensive: ensure the PrereqStatus pin exists when On Activated or On Prerequisite Status Flipped is exposed. Data
    // params few delegates share get dropped by some UE 5.6 paths during the unified pin pass.
    if ((bExposeOnActivated || bExposeOnPrerequisiteStatusFlipped) && !FindPin(TEXT("PrereqStatus")))
    {
        FCreatePinParams PinParams;
        UEdGraphPin* Pin = CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Struct,
            FQuestPrereqStatus::StaticStruct(), TEXT("PrereqStatus"), PinParams);
        if (Pin)
        {
            Pin->PinFriendlyName = NSLOCTEXT("SimpleQuestEditor", "PrereqStatusLabel", "Prereq Status");
        }
    }

    // Defensive: Blockers pin, SHARED by On Give Blocked and On Progress Refused - both delegates declare a
    // parameter of that name and type, and the base expansion aggregates pins by name across delegates. Create it
    // when either exec is exposed, same rule GiverActor already follows below.
    if ((bExposeOnGiveBlocked || bExposeOnProgressRefused) && !FindPin(TEXT("Blockers")))
    {
        FCreatePinParams PinParams;
        PinParams.ContainerType = EPinContainerType::Array;
        UEdGraphPin* Pin = CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Struct,
            FQuestActivationBlocker::StaticStruct(), TEXT("Blockers"), PinParams);
        if (Pin)
        {
            Pin->PinFriendlyName = NSLOCTEXT("SimpleQuestEditor", "BlockersLabel", "Blockers");
        }
    }

    // Defensive: TriggerContext pin (unique to On Progress Refused).
    if (bExposeOnProgressRefused && !FindPin(TEXT("TriggerContext")))
    {
        FCreatePinParams PinParams;
        UEdGraphPin* Pin = CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Struct,
            FQuestObjectiveTriggerContext::StaticStruct(), TEXT("TriggerContext"), PinParams);
        if (Pin)
        {
            Pin->PinFriendlyName = NSLOCTEXT("SimpleQuestEditor", "TriggerContextLabel", "Trigger Context");
        }
    }

    // Defensive: AttemptedTagName + Reason pins (unique to On Activation Failed).
    if (bExposeOnActivationFailed && !FindPin(TEXT("AttemptedTagName")))
    {
        FCreatePinParams PinParams;
        UEdGraphPin* Pin = CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Name, TEXT("AttemptedTagName"), PinParams);
        if (Pin)
        {
            Pin->PinFriendlyName = NSLOCTEXT("SimpleQuestEditor", "AttemptedTagNameLabel", "Attempted Tag Name");
        }
    }
    if (bExposeOnActivationFailed && !FindPin(TEXT("Reason")))
    {
        FCreatePinParams PinParams;
        UEdGraphPin* Pin = CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Byte,
            StaticEnum<EQuestActivationBlocker>(), TEXT("Reason"), PinParams);
        if (Pin)
        {
            Pin->PinFriendlyName = NSLOCTEXT("SimpleQuestEditor", "ReasonLabel", "Reason");
        }
    }

    // Defensive: GiverActor pin shared by On Given and On Give Blocked. Create if either exec is exposed; UE
    // base expansion aggregates pins by name across delegates with matching parameter names.
    if ((bExposeOnStarted || bExposeOnGiveBlocked) && !FindPin(TEXT("GiverActor")))
    {
        FCreatePinParams PinParams;
        UEdGraphPin* Pin = CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Object,
            AActor::StaticClass(), TEXT("GiverActor"), PinParams);
        if (Pin)
        {
            Pin->PinFriendlyName = NSLOCTEXT("SimpleQuestEditor", "GiverActorLabel", "Giver Actor");
        }
    }    
    
    // Strip exec output pins for events the designer hasn't exposed via the bExpose* properties. The proxy class
    // delegate properties still exist (Super generated a pin for each), so we surgically remove the ones we don't
    // want to surface. The corresponding subscription is gated on the proxy side via the ExposedEvents bitmask.
    // ExpandNode reinstates these temporarily so Super::ExpandNode's delegate iteration succeeds; see ExpandNode
    // body for the recreate/cleanup pair.
    auto StripIfHidden = [this](const TCHAR* PinName, bool bExpose)
    {
        if (!bExpose)
        {
            if (UEdGraphPin* Pin = FindPin(PinName))
            {
                RemovePin(Pin);
            }
        }
    };
    StripIfHidden(TEXT("OnActivated"),                  bExposeOnActivated);
    StripIfHidden(TEXT("OnEnabled"),                    bExposeOnEnabled);
    StripIfHidden(TEXT("OnDisabled"),                   bExposeOnDisabled);
    StripIfHidden(TEXT("OnGiveBlocked"),                bExposeOnGiveBlocked);
    StripIfHidden(TEXT("OnActivationFailed"),           bExposeOnActivationFailed);
    StripIfHidden(TEXT("OnStarted"),                    bExposeOnStarted);
    StripIfHidden(TEXT("OnPrerequisiteStatusFlipped"),  bExposeOnPrerequisiteStatusFlipped);
    StripIfHidden(TEXT("OnCompleted"),                  bExposeOnCompleted);
    StripIfHidden(TEXT("OnDeactivated"),                bExposeOnDeactivated);
    StripIfHidden(TEXT("OnProgress"),                   bExposeOnProgress);
    StripIfHidden(TEXT("OnProgressRefused"),            bExposeOnProgressRefused);
    StripIfHidden(TEXT("OnBlocked"),                    bExposeOnBlocked);
    StripIfHidden(TEXT("OnUnblocked"),                  bExposeOnUnblocked);
    
    // Strip exec-unique data pins when their owning exec is hidden.
    // PrereqStatus is shared by On Activated and On Prerequisite Status Flipped. Strip only when BOTH are hidden.
    if (!bExposeOnActivated && !bExposeOnPrerequisiteStatusFlipped)
    {
        if (UEdGraphPin* Pin = FindPin(TEXT("PrereqStatus"))) RemovePin(Pin);
    }
    // Blockers is shared by On Give Blocked and On Progress Refused. Strip only when BOTH are hidden.
    if (!bExposeOnGiveBlocked && !bExposeOnProgressRefused)
    {
        if (UEdGraphPin* Pin = FindPin(TEXT("Blockers"))) RemovePin(Pin);
    }
    if (!bExposeOnProgressRefused)
    {
        if (UEdGraphPin* Pin = FindPin(TEXT("TriggerContext"))) RemovePin(Pin);
    }
    if (!bExposeOnActivationFailed)
    {
        if (UEdGraphPin* Pin = FindPin(TEXT("AttemptedTagName"))) RemovePin(Pin);
        if (UEdGraphPin* Pin = FindPin(TEXT("Reason"))) RemovePin(Pin);
    }
    // GiverActor is shared by On Given and On Give Blocked. Strip only when BOTH are hidden.
    if (!bExposeOnStarted && !bExposeOnGiveBlocked)
    {
        if (UEdGraphPin* Pin = FindPin(TEXT("GiverActor"))) RemovePin(Pin);
    }
    if (!bExposeOnCompleted)
    {
        if (UEdGraphPin* OutcomePin = FindPin(TEXT("OutcomeTag")))
        {
            RemovePin(OutcomePin);
        }
    }
}

void UK2Node_ObserveQuestLifecycle::ExpandNode(FKismetCompilerContext& CompilerContext, UEdGraph* SourceGraph)
{
    // Super::ExpandNode (UK2Node_BaseAsyncTask) iterates every BlueprintAssignable multicast delegate on the
    // proxy class and looks for a matching pin on this K2 node via FindPin. If a pin's been stripped (because
    // the matching bExpose* flag is false), it errors with "Cannot find execution pin for delegate" and bails
    // before generating the AsyncTask temp variable. Workaround: temporarily reinstate the missing pins so
    // Super sees the full set, then strip them again after Super finishes. The temp pins have no user wires
    // (the user authored against the stripped pin set), so Super's intermediate-graph delegate handlers are
    // dead. Combined with the proxy's ExposedEventsMask gating subscriptions, runtime cost is zero and no
    // unexpected dispatch occurs even if the designer ignored an orphan-wire warning during compile.
    TArray<FName> TempPinNames;

    auto EnsureExecPin = [this, &TempPinNames](const TCHAR* PinName, bool bExpose)
    {
        if (!bExpose && !FindPin(PinName))
        {
            FCreatePinParams Params;
            CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Exec, PinName, Params);
            TempPinNames.Add(PinName);
        }
    };
    EnsureExecPin(TEXT("OnActivated"),                  bExposeOnActivated);
    EnsureExecPin(TEXT("OnEnabled"),                    bExposeOnEnabled);
    EnsureExecPin(TEXT("OnDisabled"),                   bExposeOnDisabled);
    EnsureExecPin(TEXT("OnGiveBlocked"),                bExposeOnGiveBlocked);
    EnsureExecPin(TEXT("OnActivationFailed"),           bExposeOnActivationFailed);
    EnsureExecPin(TEXT("OnStarted"),                    bExposeOnStarted);
    EnsureExecPin(TEXT("OnPrerequisiteStatusFlipped"),  bExposeOnPrerequisiteStatusFlipped);
    EnsureExecPin(TEXT("OnCompleted"),                  bExposeOnCompleted);
    EnsureExecPin(TEXT("OnDeactivated"),                bExposeOnDeactivated);
    EnsureExecPin(TEXT("OnProgress"),                   bExposeOnProgress);
    EnsureExecPin(TEXT("OnProgressRefused"),            bExposeOnProgressRefused);
    EnsureExecPin(TEXT("OnBlocked"),                    bExposeOnBlocked);
    EnsureExecPin(TEXT("OnUnblocked"),                  bExposeOnUnblocked);

    // Same recreate for the unique-to-one-delegate data pins. Super's iteration also looks for the delegate's
    // parameter pins by name when expanding each handler; if PrereqStatus / Blockers / GiverActor / OutcomeTag
    // are missing, the per-delegate connection step fails the same way.
    if (!bExposeOnActivated && !bExposeOnPrerequisiteStatusFlipped && !FindPin(TEXT("PrereqStatus")))
    {
        FCreatePinParams Params;
        CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Struct, FQuestPrereqStatus::StaticStruct(),
            TEXT("PrereqStatus"), Params);
        TempPinNames.Add(TEXT("PrereqStatus"));
    }
    if (!bExposeOnGiveBlocked && !bExposeOnProgressRefused && !FindPin(TEXT("Blockers")))
    {
        FCreatePinParams Params;
        Params.ContainerType = EPinContainerType::Array;
        CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Struct, FQuestActivationBlocker::StaticStruct(),
            TEXT("Blockers"), Params);
        TempPinNames.Add(TEXT("Blockers"));
    }
    if (!bExposeOnProgressRefused && !FindPin(TEXT("TriggerContext")))
    {
        FCreatePinParams Params;
        CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Struct, FQuestObjectiveTriggerContext::StaticStruct(),
            TEXT("TriggerContext"), Params);
        TempPinNames.Add(TEXT("TriggerContext"));
    }
    if (!bExposeOnActivationFailed && !FindPin(TEXT("AttemptedTagName")))
    {
        FCreatePinParams Params;
        CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Name, TEXT("AttemptedTagName"), Params);
        TempPinNames.Add(TEXT("AttemptedTagName"));
    }
    if (!bExposeOnActivationFailed && !FindPin(TEXT("Reason")))
    {
        FCreatePinParams Params;
        CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Byte, StaticEnum<EQuestActivationBlocker>(),
            TEXT("Reason"), Params);
        TempPinNames.Add(TEXT("Reason"));
    }
    if (!bExposeOnStarted && !bExposeOnGiveBlocked && !FindPin(TEXT("GiverActor")))
    {
        FCreatePinParams Params;
        CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Object, AActor::StaticClass(), TEXT("GiverActor"), Params);
        TempPinNames.Add(TEXT("GiverActor"));
    }
    if (!bExposeOnCompleted && !FindPin(TEXT("OutcomeTag")))
    {
        FCreatePinParams Params;
        CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Struct, FGameplayTag::StaticStruct(),
            TEXT("OutcomeTag"), Params);
        TempPinNames.Add(TEXT("OutcomeTag"));
    }

    Super::ExpandNode(CompilerContext, SourceGraph);

    // Base UK2Node_AsyncAction creates: factory call, AsyncTask temp variable, delegate handlers, delegate-param
    // assignment statements. What it does NOT create - at least when the factory function lives on a separate
    // class from the proxy class, as we're set up - is the assignment that copies the factory's return value into
    // the AsyncTask temp variable. Result: AsyncTask temp stays null, any designer wire from AsyncTask reads null
    // at runtime, Cancel crashes. Splice the missing assignment in here.

    // 1. Find the AsyncTask temp variable by type
    UK2Node_TemporaryVariable* AsyncTaskTemp = nullptr;
    for (UEdGraphNode* Node : SourceGraph->Nodes)
    {
        UK2Node_TemporaryVariable* TempVar = Cast<UK2Node_TemporaryVariable>(Node);
        if (!TempVar) continue;
        if (TempVar->VariableType.PinSubCategoryObject == UQuestLifecycleObserver::StaticClass())
        {
            AsyncTaskTemp = TempVar;
            break;
        }
    }
    if (!AsyncTaskTemp)
    {
        UE_LOG(LogSimpleQuestCompiler, Warning, TEXT("[ObserveQuestLifecycle::ExpandNode] AsyncTask temp variable not found - base didn't generate one"));
        return;
    }

    // 2. Find the factory call (return type matches UQuestLifecycleObserver)
    UK2Node_CallFunction* FactoryCall = nullptr;
    for (UEdGraphNode* Node : SourceGraph->Nodes)
    {
        UK2Node_CallFunction* Call = Cast<UK2Node_CallFunction>(Node);
        if (!Call) continue;
        UEdGraphPin* Ret = Call->GetReturnValuePin();
        if (Ret && Ret->PinType.PinSubCategoryObject == UQuestLifecycleObserver::StaticClass())
        {
            FactoryCall = Call;
            break;
        }
    }
    if (!FactoryCall) return;

    UEdGraphPin* FactoryThen = FactoryCall->GetThenPin();
    UEdGraphPin* FactoryReturn = FactoryCall->GetReturnValuePin();
    UEdGraphPin* TempVarPin = AsyncTaskTemp->FindPin(TEXT("Variable"));
    if (!FactoryThen || !FactoryReturn || !TempVarPin) return;

    // 3. Spawn an assignment statement: AsyncTaskTemp = Factory return value
    UK2Node_AssignmentStatement* Assignment = CompilerContext.SpawnIntermediateNode<UK2Node_AssignmentStatement>(this, SourceGraph);
    Assignment->AllocateDefaultPins();

    UEdGraphPin* AssignExec = Assignment->FindPin(UEdGraphSchema_K2::PN_Execute);
    UEdGraphPin* AssignThen = Assignment->FindPin(UEdGraphSchema_K2::PN_Then);
    UEdGraphPin* AssignVariable = Assignment->GetVariablePin();
    UEdGraphPin* AssignValue = Assignment->GetValuePin();
    if (!AssignExec || !AssignThen || !AssignVariable || !AssignValue) return;

    // 4. Splice the assignment between Factory.Then and whatever followed (typically the IsValid → bind-delegates chain).
    //    Capture existing successors → break the link → re-route Factory.Then → Assignment.Exec → Assignment.Then → original successors.
    TArray<UEdGraphPin*> OriginalSuccessors = FactoryThen->LinkedTo;
    FactoryThen->BreakAllPinLinks();
    FactoryThen->MakeLinkTo(AssignExec);
    for (UEdGraphPin* Successor : OriginalSuccessors)
    {
        AssignThen->MakeLinkTo(Successor);
    }

    // 5. Wire the assignment's Variable input to AsyncTaskTemp's variable pin (assigning into the temp's storage)
    //    and the Value input to Factory.Return.
    AssignVariable->MakeLinkTo(TempVarPin);
    AssignValue->MakeLinkTo(FactoryReturn);

    // 6. Notify type propagation so the wildcard pins on the Assignment node resolve to UQuestLifecycleObserver*.
    Assignment->NotifyPinConnectionListChanged(AssignVariable);
    Assignment->NotifyPinConnectionListChanged(AssignValue);

    // 7. Stuff the computed exposure mask into the factory call's ExposedEvents parameter pin. The pin is hidden
    //    via the factory function's HidePin meta. Designers configure exposure via the K2 node's bExpose* booleans
    //    instead. Setting the per-instance DefaultValue is what makes those booleans take effect at runtime.
    const int32 Mask = ComputeExposureMask();
    if (UEdGraphPin* MaskPin = FactoryCall->FindPin(TEXT("ExposedEvents")))
    {
        MaskPin->DefaultValue = FString::FromInt(Mask);
    }
    else
    {
        UE_LOG(LogSimpleQuestCompiler, Warning, TEXT("[ObserveQuestLifecycle::ExpandNode] ExposedEvents pin not found on factory call - exposure mask not applied"));
    }

    if (Mask == 0)
    {
        CompilerContext.MessageLog.Warning(*FString::Printf(TEXT(
            "@@: Observe Quest Lifecycle has no exposed event pins - subscription will be a no-op. ")
            TEXT("Enable at least one event under Pins | <phase> in the Details panel.")), this);
    }

    UE_LOG(LogSimpleQuestCompiler, Log, TEXT("[ObserveQuestLifecycle::ExpandNode] Inserted AsyncTask = factory-return assignment; ExposedEvents mask = %d"), Mask);

    // Cleanup: remove the temp pins so the K2 node's saved pin set matches the bExpose* configuration. Without
    // this, the temp pins persist across save/load and surface as ghost pins in the graph editor on next open.
    // Done after the existing custom expansion finishes so any code that runs between Super and here can still
    // FindPin the temp pins if it needs to.
    for (const FName& Name : TempPinNames)
    {
        if (UEdGraphPin* TempPin = FindPin(Name))
        {
            RemovePin(TempPin);
        }
    }
}

void UK2Node_ObserveQuestLifecycle::PostPlacedNewNode()
{
    Super::PostPlacedNewNode();

    // Pre-populate proxy fields BEFORE AllocateDefaultPins runs. UE 5.6's spawner invokes the order:
    //   PostPlacedNewNode → AllocateDefaultPins → CustomizeNodeDelegate
    // Our CustomizeNodeDelegate sets these same fields, but it runs AFTER AllocateDefaultPins, by which
    // point the base's pin generation has already given up on AsyncTask + delegate-unique data pins
    // (it iterates GetProxyClass(), which is still null at that moment).
    //
    // Setting the proxy fields here means base's AllocateDefaultPins sees the correct proxy reference
    // and generates the full pin set naturally. No defensive overrides needed downstream.
    if (UFunction* FactoryFunc = USimpleQuestBlueprintLibrary::StaticClass()->FindFunctionByName(
        GET_FUNCTION_NAME_CHECKED(USimpleQuestBlueprintLibrary, ObserveQuestLifecycle)))
    {
        FObjectProperty* ReturnProperty = CastField<FObjectProperty>(FactoryFunc->GetReturnProperty());
        ProxyFactoryFunctionName = FactoryFunc->GetFName();
        ProxyFactoryClass = FactoryFunc->GetOuterUClass();
        ProxyClass = ReturnProperty ? ReturnProperty->PropertyClass : nullptr;
    }
}

void UK2Node_ObserveQuestLifecycle::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
    Super::PostEditChangeProperty(PropertyChangedEvent);

    // ReconstructNode on any bExpose* toggle: the pin set is keyed off these flags. ReconstructNode preserves
    // wires to surviving pins automatically; wires to pins that disappear get reported as orphaned during the
    // next compile, which is the standard UE behavior for configurable K2 nodes.
    if (PropertyChangedEvent.Property)
    {
        const FName PropertyName = PropertyChangedEvent.Property->GetFName();
        if (PropertyName.ToString().StartsWith(TEXT("bExpose")))
        {
            ReconstructNode();
        }
    }
}

void UK2Node_ObserveQuestLifecycle::GetPinHoverText(const UEdGraphPin& Pin, FString& HoverTextOut) const
{
    const FName PinName = Pin.PinName;
    const EEdGraphPinDirection Direction = Pin.Direction;
    const bool bIsExec = Pin.PinType.PinCategory == UEdGraphSchema_K2::PC_Exec;

    // ── Inputs ─────────────────────────────────────────────────────
    if (Direction == EGPD_Input && PinName == TEXT("QuestTag"))
    {
        HoverTextOut = TEXT(
            "Quest Tag\n"
            "Gameplay Tag Structure\n\n"
            "The quest tag to subscribe to. Pass a leaf tag (e.g. SimpleQuest.Questline.MyLine.Step1) to watch a "
            "specific quest, or a parent tag (e.g. SimpleQuest.Questline.MyLine) to receive events from every "
            "descendant quest under it.");
        return;
    }

    // ── Output exec pins (per-delegate fire) ───────────────────────
    if (Direction == EGPD_Output && bIsExec)
    {
        if (PinName == TEXT("OnActivated"))
        {
            HoverTextOut = TEXT(
                "On Activated\n"
                "Exec\n\n"
                "Fires when an activation reaches the quest, with or without a giver, whatever its prereqs say. Read "
                "PrereqStatus.Leaves for hints about which prereqs the player still needs to satisfy. For whether the "
                "quest can be given right now, use On Enabled, which also waits for any block to clear.");
            return;
        }
        if (PinName == TEXT("OnEnabled"))
        {
            HoverTextOut = TEXT(
                "On Enabled\n"
                "Exec\n\n"
                "Fires when a quest waiting for its giver can be given: its prereqs are satisfied and it isn't Blocked. "
                "Fires right after On Activated when nothing is in the way, or later, once the last thing in the way "
                "clears. Use this for UI that should appear only when the player can actually take the quest.");
            return;
        }
        if (PinName == TEXT("OnDisabled"))
        {
            HoverTextOut = TEXT(
                "On Disabled\n"
                "Exec\n\n"
                "Fires when an offered quest can no longer be given: one of its prereqs stopped being satisfied, or the "
                "quest was Blocked. The offer stands, and On Enabled fires again once nothing is in the way. Bind "
                "alongside On Enabled for bidirectional UI sync.");
            return;
        }
        if (PinName == TEXT("OnGiveBlocked"))
        {
            HoverTextOut = TEXT(
                "On Give Blocked\n"
                "Exec\n\n"
                "Fires when a give attempt was refused by the manager. Blockers carries the structured array "
                "of blocker reasons (PrereqUnmet, AlreadyLive, Blocked, etc.); designer branches on Reason for "
                "contextual refusal dialogue. GiverActor identifies which actor's component initiated the "
                "attempt - useful for telemetry, party UI, multi-giver scenarios. Always-subscribed (not "
                "per-attempt one-shot like the giver component); use this for global / observer subscriptions.");
            return;
        }
        if (PinName == TEXT("OnActivationFailed"))
        {
            HoverTextOut = TEXT(
                "On Activation Failed\n"
                "Exec\n\n"
                "Fires when an activation attempt against this quest was refused. Reason carries why "
                "(UnknownQuest, AlreadyLive, AlreadyPendingGiver, Blocked). Attempted Tag Name is the raw name that "
                "was asked for and is populated even when Quest Tag is empty - which is exactly the UnknownQuest "
                "stale-tag case, so read it when you need to report what was requested rather than what resolved. "
                "Debug-leaning by default; also useful for refusal-fanfare gameplay.");
            return;
        }
        if (PinName == TEXT("OnStarted"))
        {
            HoverTextOut = TEXT(
                "On Started\n"
                "Exec\n\n"
                "Fires when the subscribed quest enters the Live state - its objectives are bound and ticking. "
                "Typical wiring: music swap, target activation, gameplay-state changes, anything that should run "
                "only once the quest is truly underway.");
            return;
        }
        if (PinName == TEXT("OnPrerequisiteStatusFlipped"))
        {
            HoverTextOut = TEXT(
                "On Prerequisite Status Flipped\n"
                "Exec\n\n"
                "Fires when the quest's prereqs as a whole become met, or stop being met. Branch on Prereq Status's "
                "bSatisfied to tell which. Covers a quest waiting for its giver, and a running Step whatever its prereqs "
                "gate. On Activated carries where they stand to start with, so wire both to keep something like a "
                "'locked' light correct from the beginning. A block doesn't fire this: a Blocked quest can have every "
                "prereq met.");
            return;
        }
        if (PinName == TEXT("OnProgress"))
        {
            HoverTextOut = TEXT(
                "On Progress\n"
                "Exec\n\n"
                "Fires on objective progress ticks during the Live phase. Context.CompletionContext carries "
                "CurrentCount / RequiredCount / TriggeredActor / Instigator - break the struct to read them. "
                "Fires once per progress tick, not just on milestones.");
            return;
        }
        if (PinName == TEXT("OnProgressRefused"))
        {
            HoverTextOut = TEXT(
                "On Progress Refused\n"
                "Exec\n\n"
                "Fires when progress on a Live quest is refused because its gate isn't open - prereq unsatisfied, Blocked "
                "state, and similar. That covers a trigger fire and the objective's own input. The run-phase partner to On "
                "Give Blocked, and it shares the same Blockers pin. Trigger Context identifies what attempted the progress. "
                "Use it for 'that didn't work, and here's why' feedback at the point of interaction.");
            return;
        }
        if (PinName == TEXT("OnCompleted"))
        {
            HoverTextOut = TEXT(
                "On Completed\n"
                "Exec\n\n"
                "Fires when the subscribed quest resolves. Outcome Tag tells you which outcome fired - switch "
                "on it to branch by Victory / Defeat / Negotiated / etc. The subscription stays bound after this "
                "event; if you only want to react once, wire Cancel into the Async Task pin.");
            return;
        }
        if (PinName == TEXT("OnDeactivated"))
        {
            HoverTextOut = TEXT(
                "On Deactivated\n"
                "Exec\n\n"
                "Fires when the subscribed quest is interrupted before completing (abandon, faction shift, "
                "external Deactivate request). Useful for cleanup - dismiss UI, deactivate markers, revert "
                "music. Blocking a quest doesn't fire this unless Also Deactivate is on.");
            return;
        }
        if (PinName == TEXT("OnBlocked"))
        {
            HoverTextOut = TEXT(
                "On Blocked\n"
                "Exec\n\n"
                "Fires when the quest is locked by a Set Blocked node or Set Quest Blocked. A running quest stays "
                "running, but it can't progress until the block is cleared, so use this to show it as locked. "
                "Blocking a Quest blocks everything inside it too, and this fires once for each of them. Read "
                "Quest Tag to see which one.");
            return;
        }
        if (PinName == TEXT("OnUnblocked"))
        {
            HoverTextOut = TEXT(
                "On Unblocked\n"
                "Exec\n\n"
                "Fires when the block on the quest is cleared by a Clear Blocked node or Clear Quest Blocked. "
                "Unblocking a Quest unblocks everything inside it too, and this fires once for each of them. "
                "Read Quest Tag to see which one.");
            return;
        }
    }

    // ── Output data pins ───────────────────────────────────────────
    if (Direction == EGPD_Output && !bIsExec)
    {
        if (PinName == TEXT("QuestTag"))
        {
            HoverTextOut = TEXT(
                "Quest Tag\n"
                "Gameplay Tag Structure\n\n"
                "The canonical address of this event from the perspective of the graph asset that originated "
                "it - answers 'what graph asset and node sent me this event?' When the publishing node lives "
                "in a LinkedQuestline graph that's been inlined under another, this can be the inlining outer "
                "graph's address rather than the linked asset's, and may not be a descendant of your actual "
                "subscription tag. Use Matched Channel for the address relative to what you subscribed to.");
            return;
        }
        if (PinName == TEXT("MatchedChannel"))
        {
            HoverTextOut = TEXT(
                "Matched Channel\n"
                "Gameplay Tag Structure\n\n"
                "The address of this event in the context you actually subscribed to - the longest channel "
                "from the publish set where your subscription tag is a prefix. Guaranteed to be either your "
                "subscription tag itself or a descendant of it. Answers 'what's the address of this event "
                "in the context I cared about?' For subscribers bound at a parent tag, this is the specific "
                "descendant that matched your subscription's hierarchy walk; for subscribers bound at an "
                "inlined-asset perspective, this is the perspective's address even when the originating "
                "graph is a different one.");
            return;
        }
        if (PinName == TEXT("OutcomeTag"))
        {
            HoverTextOut = TEXT(
                "Outcome Tag\n"
                "Gameplay Tag Structure\n\n"
                "Only relevant to On Completed.\n\n"
                "The outcome the quest resolved with - only meaningful on the On Completed pin. For catch-up "
                "notifications (quest already resolved before binding), the outcome is recovered from this "
                "session's resolution registry. Empty (no tag) only when no record exists for this quest "
                "(e.g., it never resolved this session, or registry state was reset).");
            return;
        }
        if (PinName == TEXT("Context"))
        {
            HoverTextOut = TEXT(
                "Context\n"
                "Quest Event Context Structure\n\n"
                "The full event payload - Triggered Actor, Instigator, Node Info (quest tag + display name), "
                "and Custom Data. Break the struct (right-click → Split Struct Pin) or use member-access nodes "
                "to read individual fields. On the On Progress pin, Context.CompletionContext carries the progress "
                "counters.");
            return;
        }
        if (PinName == TEXT("Subscription"))
        {
            HoverTextOut = TEXT(
                "Subscription\n"
                "Quest Event Subscription Object Reference\n\n"
                "Reference to this subscription instance. Wire directly to a Cancel call when an exec pin fires "
                "(e.g. cancel-after-first-completion), or promote to a variable to hold the reference for later "
                "cancellation from elsewhere (e.g. End Play, player death). The subscription is otherwise "
                "GameInstance-scoped - it stays bound until manually cancelled or the game tears down.");
            return;
        }
        if (PinName == TEXT("PrereqStatus"))
        {
            HoverTextOut = TEXT(
                "Prereq Status\n"
                "Quest Prereq Status Structure\n\n"
                "Relevant to On Activated and On Prerequisite Status Flipped.\n\n"
                "Snapshot of the quest's prereq evaluation at the moment the event fired. Leaves carries per-leaf "
                "evaluation detail (filter to !bSatisfied entries to know which prereqs are unmet). bIsAlways is true "
                "when the quest has no prereq expression wired. This covers prereqs only: a Blocked quest can't be given "
                "even when bSatisfied is true, so use On Enabled for that.");
            return;
        }
        if (PinName == TEXT("Blockers"))
        {
            HoverTextOut = TEXT(
                "Blockers\n"
                "Array of Quest Activation Blocker Structures\n\n"
                "Relevant to On Give Blocked and On Progress Refused.\n\n"
                "Structured reasons the give or the progress was refused. State-fact blockers (UnknownQuest, AlreadyLive, "
                "Blocked, Deactivated, NotPendingGiver) come first; PrereqUnmet last with UnsatisfiedLeafTags "
                "populated. Designer branches on Reason to produce contextual refusal dialogue.");
            return;
        }
        if (PinName == TEXT("GiverActor"))
        {
            HoverTextOut = TEXT(
                "Giver Actor\n"
                "Actor Object Reference\n\n"
                "Only relevant to On Started or On Give Blocked.\n\n"
                "The giver actor associated with this event. On On Started, this is the actor whose component "
                "delivered the quest - null if the quest started without giver involvement (non-giver "
                "activation path). On On Give Blocked, this is the actor whose component initiated the refused "
                "attempt. Useful for attributing the event to a specific NPC in dialogue / telemetry / "
                "multi-giver coordination.");
            return;
        }
    }

    // Fallback to base. Covers Begin exec input, hidden WorldContext, and anything else we haven't named.
    Super::GetPinHoverText(Pin, HoverTextOut);
}

FSlateIcon UK2Node_ObserveQuestLifecycle::GetIconAndTint(FLinearColor& OutColor) const
{
	OutColor = FLinearColor::White;
	// Reuses the existing Questline class icon registered by FSimpleQuestEditor::StartupModule - same brush
	// UK2Node_CompleteObjectiveWithOutcome uses. No new style-set entry needed.
	return FSlateIcon(TEXT("SimpleQuestStyle"), TEXT("ClassIcon.QuestlineGraph"));
}

void UK2Node_ObserveQuestLifecycle::GetMenuActions(FBlueprintActionDatabaseRegistrar& ActionRegistrar) const
{
    const UClass* ActionKey = GetClass();
    if (!ActionRegistrar.IsOpenForRegistration(ActionKey)) return;

    // Factory lives on USimpleQuestBlueprintLibrary (not on UQuestLifecycleObserver) so UK2Node_AsyncAction's
    // base iteration doesn't scan it - this K2 node is the only entry point for the Observe Quest Lifecycle action.
    UFunction* FactoryFunc = USimpleQuestBlueprintLibrary::StaticClass()->FindFunctionByName(
        GET_FUNCTION_NAME_CHECKED(USimpleQuestBlueprintLibrary, ObserveQuestLifecycle));
    if (!FactoryFunc) return;

    UBlueprintNodeSpawner* Spawner = UBlueprintFunctionNodeSpawner::Create(FactoryFunc);
    if (!Spawner) return;

    Spawner->NodeClass = GetClass();

    // Palette-row icon. The palette uses DefaultMenuSignature.Icon rather than calling GetIconAndTint on
    // a template node, so we have to set it explicitly, otherwise the right-click search shows the default
    // F (function) glyph regardless of what GetIconAndTint returns.
    Spawner->DefaultMenuSignature.Icon = FSlateIcon(TEXT("SimpleQuestStyle"), TEXT("ClassIcon.QuestlineGraph"));
    Spawner->DefaultMenuSignature.IconTint = FLinearColor::White;

    // CustomizeNodeDelegate: post-spawn hook that populates ProxyFactoryFunctionName / ProxyFactoryClass /
    // ProxyClass on the node. Without it, the base UK2Node_AsyncAction machinery has no idea what proxy class
    // this node wraps and can't auto-generate input + output pins. Mirrors what the base's GetMenuActions does.
    TWeakObjectPtr<UFunction> FactoryFuncWeak = MakeWeakObjectPtr(FactoryFunc);
    Spawner->CustomizeNodeDelegate = UBlueprintFunctionNodeSpawner::FCustomizeNodeDelegate::CreateLambda(
        [FactoryFuncWeak](UEdGraphNode* NewNode, bool bIsTemplateNode)
        {
            UK2Node_ObserveQuestLifecycle* AsyncNode = CastChecked<UK2Node_ObserveQuestLifecycle>(NewNode);
            if (UFunction* Func = FactoryFuncWeak.Get())
            {
                FObjectProperty* ReturnProperty = CastField<FObjectProperty>(Func->GetReturnProperty());
                AsyncNode->ProxyFactoryFunctionName = Func->GetFName();
                AsyncNode->ProxyFactoryClass = Func->GetOuterUClass();
                AsyncNode->ProxyClass = ReturnProperty ? ReturnProperty->PropertyClass : nullptr;
            }
        });

    ActionRegistrar.AddBlueprintAction(ActionKey, Spawner);
}

void UK2Node_ObserveQuestLifecycle::GetNodeContextMenuActions(UToolMenu* Menu, UGraphNodeContextMenuContext* Context) const
{
    Super::GetNodeContextMenuActions(Menu, Context);
    if (Context->Pin) return;  // pin context, not node context

    TWeakObjectPtr<UK2Node_ObserveQuestLifecycle> WeakThis(const_cast<UK2Node_ObserveQuestLifecycle*>(this));
    auto AddToggle = [WeakThis](FToolMenuSection& Section, const FText& Label, bool* PropPtr)
    {
        Section.AddMenuEntry(
            FName(*Label.ToString()),
            Label,
            FText::Format(NSLOCTEXT("ObserveQuestLifecycle", "ToggleTooltip",
                "Show or hide the {0} exec pin on this node."), Label),
            FSlateIcon(),
            FUIAction(
            FExecuteAction::CreateLambda([WeakThis, PropPtr]()
                {
                    if (UK2Node_ObserveQuestLifecycle* Node = WeakThis.Get())
                    {
                        const FScopedTransaction Transaction(NSLOCTEXT("ObserveQuestLifecycle", "ToggleEventTransaction", "Toggle Quest Event Pin"));
                        Node->Modify();
                        *PropPtr = !*PropPtr;
                        Node->ReconstructNode();
                    }
                }),
                FCanExecuteAction(),
                FIsActionChecked::CreateLambda([PropPtr]() { return *PropPtr; })),
            EUserInterfaceActionType::Check);
    };

    {
        FToolMenuSection& Section = Menu->AddSection("ObserveQuestLifecycle_Offer",
            NSLOCTEXT("ObserveQuestLifecycle", "OfferPhase", "Exposed Events - Offer Phase"));
        AddToggle(Section, NSLOCTEXT("ObserveQuestLifecycle", "OnActivated", "On Activated"),
            const_cast<bool*>(&bExposeOnActivated));
        AddToggle(Section, NSLOCTEXT("ObserveQuestLifecycle", "OnEnabled", "On Enabled"),
            const_cast<bool*>(&bExposeOnEnabled));
        AddToggle(Section, NSLOCTEXT("ObserveQuestLifecycle", "OnDisabled", "On Disabled"),
            const_cast<bool*>(&bExposeOnDisabled));
        AddToggle(Section, NSLOCTEXT("ObserveQuestLifecycle", "OnGiveBlocked", "On Give Blocked"),
            const_cast<bool*>(&bExposeOnGiveBlocked));
        AddToggle(Section, NSLOCTEXT("ObserveQuestLifecycle", "OnActivationFailed", "On Activation Failed"),
            const_cast<bool*>(&bExposeOnActivationFailed));
    }
    {
        FToolMenuSection& Section = Menu->AddSection("ObserveQuestLifecycle_Run",
            NSLOCTEXT("ObserveQuestLifecycle", "RunPhase", "Exposed Events - Run Phase"));
        AddToggle(Section, NSLOCTEXT("ObserveQuestLifecycle", "OnStarted", "On Started"),
        const_cast<bool*>(&bExposeOnStarted));
        AddToggle(Section, NSLOCTEXT("ObserveQuestLifecycle", "OnPrerequisiteStatusFlipped", "On Prerequisite Status Flipped"),
            const_cast<bool*>(&bExposeOnPrerequisiteStatusFlipped));
        AddToggle(Section, NSLOCTEXT("ObserveQuestLifecycle", "OnProgress", "On Progress"),
            const_cast<bool*>(&bExposeOnProgress));
        AddToggle(Section, NSLOCTEXT("ObserveQuestLifecycle", "OnProgressRefused", "On Progress Refused"),
            const_cast<bool*>(&bExposeOnProgressRefused));
    }
    {
        FToolMenuSection& Section = Menu->AddSection("ObserveQuestLifecycle_End",
            NSLOCTEXT("ObserveQuestLifecycle", "EndPhase", "Exposed Events - End Phase"));
        AddToggle(Section, NSLOCTEXT("ObserveQuestLifecycle", "OnCompleted", "On Completed"),
            const_cast<bool*>(&bExposeOnCompleted));
        AddToggle(Section, NSLOCTEXT("ObserveQuestLifecycle", "OnDeactivated", "On Deactivated"),
            const_cast<bool*>(&bExposeOnDeactivated));
        AddToggle(Section, NSLOCTEXT("ObserveQuestLifecycle", "OnBlocked", "On Blocked"),
            const_cast<bool*>(&bExposeOnBlocked));
        AddToggle(Section, NSLOCTEXT("ObserveQuestLifecycle", "OnUnblocked", "On Unblocked"),
            const_cast<bool*>(&bExposeOnUnblocked));
    }
}

FString UK2Node_ObserveQuestLifecycle::GetPinMetaData(FName InPinName, FName InKey)
{
    // Override the QuestTag pin's Categories filter to compose the default SimpleQuest.Questline
    // namespace with adopter-configured additional namespaces from USimpleQuestSettings. Inherited
    // UPARAM meta on USimpleQuestBlueprintLibrary::ObserveQuestLifecycle is compile-time baked; this
    // override is what lets the picker filter stay settings-driven.
    if (InPinName == TEXT("QuestTag") && InKey == TEXT("Categories"))
    {
        return GetDefault<USimpleQuestSettings>()->ComposeQuestlinePickerCategories();
    }
    return Super::GetPinMetaData(InPinName, InKey);
}

int32 UK2Node_ObserveQuestLifecycle::ComputeExposureMask() const
{
    int32 Mask = 0;
    if (bExposeOnActivated)                 Mask |= static_cast<int32>(EQuestEventTypes::Activated);
    if (bExposeOnEnabled)                   Mask |= static_cast<int32>(EQuestEventTypes::Enabled);
    if (bExposeOnDisabled)                  Mask |= static_cast<int32>(EQuestEventTypes::Disabled);
    if (bExposeOnGiveBlocked)               Mask |= static_cast<int32>(EQuestEventTypes::GiveBlocked);
    if (bExposeOnActivationFailed)          Mask |= static_cast<int32>(EQuestEventTypes::ActivationFailed);
    if (bExposeOnStarted)                   Mask |= static_cast<int32>(EQuestEventTypes::Started);
    if (bExposeOnPrerequisiteStatusFlipped) Mask |= static_cast<int32>(EQuestEventTypes::PrerequisiteStatusFlipped);
    if (bExposeOnProgress)                  Mask |= static_cast<int32>(EQuestEventTypes::Progress);
    if (bExposeOnProgressRefused)           Mask |= static_cast<int32>(EQuestEventTypes::ProgressRefused);
    if (bExposeOnCompleted)                 Mask |= static_cast<int32>(EQuestEventTypes::Completed);
    if (bExposeOnDeactivated)               Mask |= static_cast<int32>(EQuestEventTypes::Deactivated);
    if (bExposeOnBlocked)                   Mask |= static_cast<int32>(EQuestEventTypes::Blocked);
    if (bExposeOnUnblocked)                 Mask |= static_cast<int32>(EQuestEventTypes::Unblocked);
    return Mask;
}


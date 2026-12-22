// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Utilities/QuestActivationGuard.h"

#include "Quests/Quest.h"
#include "Quests/QuestNodeBase.h"
#include "Utilities/QuestLifecycleQuery.h"


namespace FQuestActivationGuard
{
    EQuestActivationGuardDecision DecideFromInputs(const FQuestActivationGuardInputs& In)
    {
        // Diamond - Step refusal. Step Live or PendingGiver corrupts lifecycle invariants
        // on re-entry; the caller logs the refusal and returns without touching state.
        if (!In.bIsContainer && In.bIsLive)
        {
            return EQuestActivationGuardDecision::RefuseStepAlreadyLive;
        }
        if (!In.bIsContainer && In.bIsPendingGiver)
        {
            return EQuestActivationGuardDecision::RefuseStepAlreadyPendingGiver;
        }

        // Container reentry tracker - returned at the end if no other decision fires. A
        // re-entering container with a registered giver may still hit GiverGateFire or the
        // path-aware skip.
        const bool bContainerReentry = In.bIsContainer && (In.bIsLive || In.bIsPendingGiver);

        // Is this activation the giver's to decide? Not when it is the give itself: an accepted give re-activates the node with
        // the bypass flag set, to route past the gate.
        const bool bGiverDecides = In.bHasRegisteredGiver && !In.bBypassGiverGate;

        // Giver gate. Asked before Block, so a Blocked node is still offered and the player can reach its giver and be told no.
        // Block gates the give instead, as unmet prerequisites do: the offer isn't Enabled, and HandleGiveQuestEvent refuses it.
        if (bGiverDecides && !In.bAllReachableStepsAlreadyLive)
        {
            return EQuestActivationGuardDecision::GiverGateFire;
        }

        // Block gate. Past this point the node runs, and a Blocked node doesn't: not with no giver to offer it, not on an
        // accepted give, and not by a container re-entering through the path-aware skip below. Block never defers, so clearing it
        // replays nothing - the next activation is a fresh request. Holding one for later is what Hold Quest Advancement is for.
        if (In.bIsBlocked)
        {
            return EQuestActivationGuardDecision::RefuseBlocked;
        }

        // Path-aware skip. Every Step this activation reaches is already running, so the giver has nothing left to offer.
        if (bGiverDecides)
        {
            return EQuestActivationGuardDecision::GiverGateSkipPathAware;
        }

        return bContainerReentry
            ? EQuestActivationGuardDecision::ContainerReentry
            : EQuestActivationGuardDecision::Proceed;
    }

    EQuestActivationGuardDecision Evaluate(
        const UWorldStateSubsystem* WS,
        const UQuestNodeBase* Instance,
        FGameplayTag NodeTag,
        FGameplayTag IncomingOutcomeTag,
        bool bBypassGiverGate,
        bool bHasRegisteredGiver)
    {
        if (!Instance || !NodeTag.IsValid())
        {
            // Preserves ActivateNodeByTag's degenerate-case behavior - invalid tag falls
            // through to the downstream Activate call without firing any guard.
            return EQuestActivationGuardDecision::Proceed;
        }

        FQuestActivationGuardInputs Inputs;
        Inputs.bIsContainer        = Instance->IsContainerNode();
        Inputs.bIsLive             = FQuestLifecycleQuery::IsLive(WS, NodeTag);
        Inputs.bIsPendingGiver     = FQuestLifecycleQuery::IsPendingGiver(WS, NodeTag);
        Inputs.bIsBlocked          = FQuestLifecycleQuery::IsBlocked(WS, NodeTag);
        Inputs.bBypassGiverGate    = bBypassGiverGate;
        Inputs.bHasRegisteredGiver = bHasRegisteredGiver;

        // Path-aware reachability - only matters for Container + has-giver + !bypass. Look
        // up the entered Activate pin's reachable Step subset (outcome-keyed first, falling
        // back to Any-Outcome / NAME_None), then probe each Step's Live fact. All-live
        // means the giver has no work to enable; gate skips.
        if (Inputs.bIsContainer && Inputs.bHasRegisteredGiver && !Inputs.bBypassGiverGate)
        {
            if (const UQuest* Container = Cast<UQuest>(Instance))
            {
                const FName PinKey = IncomingOutcomeTag.IsValid() ? IncomingOutcomeTag.GetTagName() : NAME_None;
                const FQuestReachableSteps* Reachable = Container->GetReachableStepsByActivatePin().Find(PinKey);
                if (!Reachable)
                {
                    Reachable = Container->GetReachableStepsByActivatePin().Find(NAME_None);
                }
                if (Reachable && !Reachable->StepTags.IsEmpty())
                {
                    Inputs.bAllReachableStepsAlreadyLive = true;
                    for (const FGameplayTag& StepTag : Reachable->StepTags)
                    {
                        if (!FQuestLifecycleQuery::IsLive(WS, StepTag))
                        {
                            Inputs.bAllReachableStepsAlreadyLive = false;
                            break;
                        }
                    }
                }
            }
        }

        return DecideFromInputs(Inputs);
    }
}


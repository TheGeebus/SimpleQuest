// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/ActivationGroupSetterNode.h"

#include "SimpleQuestLog.h"
#include "Events/QuestActivationGroupTriggeredEvent.h"
#include "Subsystems/SignalSubsystem.h"

void UActivationGroupSetterNode::ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const
{
    // Intentionally skips Super - utility nodes do not write Active or publish FQuestStartedEvent.

    WorkThenForward(Call, GroupTag.IsValid() ? 1 : 0);
}

void UActivationGroupSetterNode::DoWork(const FQuestNodeCall& Call, const int32 Index) const
{
    UGameInstance* GI = Call.GetGame();
    if (!GI) return;

    // Transient signal: payload threads what this Setter was activated with - the params, OriginChain, and OriginatingEventID -
    // so Listener-side stamping can mirror ChainToNextNodes::StampAndActivate. SourceTag is signal
    // provenance only (last entry on the inbound chain, NAME_None when no upstream chain exists). Group is
    // transparent to chain bookkeeping AND to event-ID bookkeeping: Listener propagates both straight onto its
    // destinations without appending or re-minting. OriginatingEventID was stamped upstream by
    // ChainToNextNodes::StampAndActivate (or default-constructed if we were activated
    // outside a cascade); pass it through so the wrapper-completion gate downstream sees the right identity.
    if (USignalSubsystem* Signals = GI->GetSubsystem<USignalSubsystem>())
    {
        const FQuestObjectiveActivationParams Incoming = GetPendingActivationContext(Call).IncomingParams;
        const FName ProvenanceSource = Incoming.OriginChain.Num() > 0
            ? Incoming.OriginChain.Last().GetTagName()
            : NAME_None;

        FQuestActivationGroupTriggeredEvent Event(GroupTag, Incoming, ProvenanceSource, Incoming.OriginChain, Incoming.OriginatingEventID);
        Event.Since = GetActingSince(Call);
        Signals->PublishMessage(GroupTag, Event);

        UE_LOG(LogSimpleQuestActivation, Verbose,
            TEXT("ActivationGroupSetter '%s' published transient signal - source='%s' chain-depth=%d eventGuid=%s"),
            *GroupTag.ToString(),
            *ProvenanceSource.ToString(),
            Incoming.OriginChain.Num(),
            *Incoming.OriginatingEventID.AuthoredNodeGuid.ToString(EGuidFormats::Short));
    }
}
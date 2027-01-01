// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/PrereqGateNode.h"

#include "SimpleQuestLog.h"
#include "Subsystems/QuestManagerSubsystem.h"

void UPrereqGateNode::ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const
{
	// Intentionally skips Super - gate is a utility node and does not write Live or publish FQuestStartedEvent.
	// The prereq evaluation + deferral happens in Super::Activate; this method runs when prereqs are confirmed
	// satisfied (immediately at activation, or when the quest manager, which was listening for them, wakes the gate).

	// Per-event-ID dedupe. When the same cascade event reaches the gate via both the prereq deferral path and
	// a direct Enter wire (Step whose completion both satisfies the gate's last prereq AND cascades into
	// Gate.Enter), the two paths arrive sequentially on a single call stack carrying the same OriginatingEventID.
	// Compare the most-recent incoming event ID (noted on this game's record of the gate by Activate, or by the quest
	// manager from the event that woke the gate) against the one this game's gate last passed on. Both-valid + matching = dedupe.
	UQuestManagerSubsystem* Manager = Call.GetManager();
	const FOriginatingEventID Incoming = Manager ? Manager->ReadRecord(*this).LastIncomingEventID : FOriginatingEventID{};
	if (Incoming.IsValid() && Manager->ReadRecord(*this).HandledEvents.Contains(Incoming))
	{
		UE_LOG(LogSimpleQuestActivation, Verbose,
			TEXT("UPrereqGateNode: skipping redundant fire - already fired for this cascade event (eventGuid=%s, incoming=%s)"),
			*Incoming.AuthoredNodeGuid.ToString(EGuidFormats::Short),
			*InContextualTag.ToString());
		return;
	}
	if (Manager)
	{
		// Only the last one is kept. An activation that no completion led to clears it, as it always has.
		TArray<FOriginatingEventID>& PassedOn = Manager->RecordOf(*this).HandledEvents;
		PassedOn.Reset();
		if (Incoming.IsValid()) PassedOn.Add(Incoming);
	}

	UE_LOG(LogSimpleQuestActivation, Verbose,
		TEXT("UPrereqGateNode: forwarding activation (incoming=%s, eventGuid=%s)"),
		*InContextualTag.ToString(),
		Incoming.IsValid() ? *Incoming.AuthoredNodeGuid.ToString(EGuidFormats::Short) : TEXT("(invalid)"));
	ForwardActivation(Call);
}


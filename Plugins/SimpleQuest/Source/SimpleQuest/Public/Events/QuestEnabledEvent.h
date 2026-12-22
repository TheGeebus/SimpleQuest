#pragma once

#include "Events/QuestEventBase.h"

#include "QuestEnabledEvent.generated.h"

/**
 * A give would succeed now: the quest is waiting for its giver, its prerequisites are met, and it isn't Blocked. Follows
 * FQuestActivatedEvent at once if nothing is in the way, or arrives later, when the last thing in the way clears.
 *
 * FQuestDisabledEvent is the way back. The two alternate until the quest is given or ends, so either can fire more than once
 * for one offer, and UI bound to both stays in sync.
 *
 * Only a quest with a giver publishes this. Without one, a quest goes from Activated straight to Started.
 */
USTRUCT(BlueprintType)
struct FQuestEnabledEvent : public FQuestEventBase
{	
	GENERATED_BODY()
	
	FQuestEnabledEvent() = default;

	FQuestEnabledEvent(const FGameplayTag InQuestTag)
		: FQuestEventBase(InQuestTag) {}

	FQuestEnabledEvent(const FGameplayTag InQuestTag, const FQuestEventPayload& InContext)
		: FQuestEventBase(InQuestTag, InContext) {}
};
// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "Events/QuestEventBase.h"

#include "QuestDisabledEvent.generated.h"

/**
 * The way back from FQuestEnabledEvent: the quest is still waiting for its giver, but a give would no longer succeed. Either a
 * prerequisite stopped being met (its fact was removed, or a fact under a NOT was added), or the quest was Blocked, in which
 * case FQuestBlockedEvent arrives just before this. FQuestEnabledEvent fires again once nothing is in the way.
 *
 * Bind both for UI that shows whether the quest can be given right now, such as a locked and unlocked indicator.
 *
 * A quest offered with something already in the way doesn't publish this. It just hasn't published FQuestEnabledEvent yet.
 * Giving the quest or ending it doesn't publish this either.
 */
USTRUCT(BlueprintType)
struct FQuestDisabledEvent : public FQuestEventBase
{
	GENERATED_BODY()

	FQuestDisabledEvent() = default;

	explicit FQuestDisabledEvent(const FGameplayTag InQuestTag)
		: FQuestEventBase(InQuestTag) {}

	FQuestDisabledEvent(const FGameplayTag InQuestTag, const FQuestEventPayload& InContext)
		: FQuestEventBase(InQuestTag, InContext) {}
};
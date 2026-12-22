// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "Events/QuestEventBase.h"
#include "Quests/Types/PrerequisiteExpression.h"

#include "QuestPrereqStatusFlippedEvent.generated.h"

/**
 * A quest's prerequisites just became met, or just stopped being met. PrereqStatus.bSatisfied says which, and its Leaves say
 * where each prerequisite stands. Published only when the overall answer changes, not each time one prerequisite does.
 *
 * Starts after FQuestActivatedEvent and stops when the quest ends:
 *   - While it waits for its giver, FQuestEnabledEvent or FQuestDisabledEvent follows if this changes whether it can be given.
 *   - While a Step runs, whatever its prerequisites gate, progress or completion, has just opened or closed. If the Step was
 *     holding a completion for them, FQuestEndedEvent follows.
 *   - A Quest or Linked Questline that is already running doesn't publish this. Its prerequisites only decide whether it starts.
 *
 * FQuestActivatedEvent carries the answer to start from, so bind both to follow it from the beginning: a lever that lights up
 * while it can be used, for example. A subscriber that binds late is caught up through FQuestActivatedEvent, which carries the
 * current answer; there is no catch-up for this event itself.
 *
 * This covers prerequisites only. A Blocked quest can't be given or progressed even with all of them met. A prerequisite whose
 * source quest has an advancement hold on it also reads as met here, though a completion waiting on it stays held.
 */
USTRUCT(BlueprintType)
struct FQuestPrereqStatusFlippedEvent : public FQuestEventBase
{
	GENERATED_BODY()

	FQuestPrereqStatusFlippedEvent() = default;

	explicit FQuestPrereqStatusFlippedEvent(const FGameplayTag InQuestTag)
		: FQuestEventBase(InQuestTag) {}

	FQuestPrereqStatusFlippedEvent(const FGameplayTag InQuestTag, const FQuestEventPayload& InContext, const FQuestPrereqStatus& InPrereqStatus)
		: FQuestEventBase(InQuestTag, InContext)
		, PrereqStatus(InPrereqStatus) {}

	/** Where the prerequisites stand now. bSatisfied is the new answer, always the opposite of the last one published. */
	UPROPERTY(BlueprintReadOnly)
	FQuestPrereqStatus PrereqStatus;
};


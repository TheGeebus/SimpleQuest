// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Quests/Types/QuestObjectiveActivationParams.h"
#include "Quests/Types/QuestResolutionRecord.h"
#include "QuestDeferredCompletion.generated.h"

/**
 * A completion that was accepted but can't go through yet: the quest's prerequisites are unmet, it is Blocked, or Resolve Quest was called
 * before anything activated it. It holds everything needed to complete the quest later exactly as it would have completed at once.
 */
USTRUCT()
struct SIMPLEQUEST_API FQuestDeferredCompletion
{
	GENERATED_BODY()

	/** The outcome the quest completes with. */
	UPROPERTY(SaveGame)
	FGameplayTag OutcomeTag;

	/** The path the completion runs. NAME_None means the outcome's own path. */
	UPROPERTY(SaveGame)
	FName PathIdentity = NAME_None;

	/** Graph when a Step's own objective completed it, External when Resolve Quest did. */
	UPROPERTY(SaveGame)
	EQuestResolutionSource Source = EQuestResolutionSource::Graph;

	/** Resolve Quest was called with Force Forward Activation, so nothing holds this back. */
	UPROPERTY(SaveGame)
	bool bForced = false;

	/** What the caller of Resolve Quest passed. Empty for an objective's completion, whose details stay on the game's record of the Step. */
	UPROPERTY(SaveGame)
	FQuestObjectiveActivationParams CallerParams;
};


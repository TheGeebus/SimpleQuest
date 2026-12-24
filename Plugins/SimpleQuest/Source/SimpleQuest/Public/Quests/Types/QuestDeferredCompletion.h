// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Quests/Types/QuestObjectiveActivationParams.h"
#include "Quests/Types/QuestResolutionRecord.h"
#include "QuestDeferredCompletion.generated.h"

/**
 * A completion a Step has accepted but that can't go through yet, because the Step's prerequisites are unmet or it is Blocked.
 * It holds everything needed to complete the Step later exactly as it would have completed at once.
 */
USTRUCT()
struct SIMPLEQUEST_API FQuestDeferredCompletion
{
	GENERATED_BODY()

	/** The outcome the Step completes with. */
	UPROPERTY()
	FGameplayTag OutcomeTag;

	/** The path the completion runs. NAME_None means the outcome's own path. */
	UPROPERTY()
	FName PathIdentity = NAME_None;

	/** Graph when the Step's own objective completed it, External when Resolve Quest did. */
	UPROPERTY()
	EQuestResolutionSource Source = EQuestResolutionSource::Graph;

	/** What the caller of Resolve Quest passed. Empty for an objective's completion, whose details stay on the Step. */
	UPROPERTY()
	FQuestObjectiveActivationParams CallerParams;
};


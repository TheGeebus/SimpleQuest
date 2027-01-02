// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "GameplayTagContainer.h"
#include "NativeGameplayTags.h"
#include "QuestEventBase.h"
#include "Quests/Types/QuestObjectiveActivationParams.h"
#include "QuestActivationRequestEvent.generated.h"

UE_DECLARE_GAMEPLAY_TAG_EXTERN(Tag_Channel_QuestActivationRequest)

/**
 * External entry point for programmatically activating a quest with runtime-supplied params. The manager subscribes to
 * Tag_Channel_QuestActivationRequest at Initialize; game code (procedural generators, dialogue systems, save/load
 * rehydration, test harnesses) publishes to this channel to drive activation without touching the manager's public API.
 *
 * Params ride through to the activating step's UQuestObjective::OnObjectiveActivated hook, where subclasses can pull
 * game-specific data from CustomData. Named fields (TargetActors, TargetClasses, NumElementsRequired) merge additively
 * with the Step's authored defaults - sets are unioned, counts are summed. See UQuestStep::ActivateInternal.
 */
USTRUCT(BlueprintType)
struct SIMPLEQUEST_API FQuestActivationRequestEvent : public FQuestEventBase
{
	GENERATED_BODY()

	FQuestActivationRequestEvent() = default;
	FQuestActivationRequestEvent(FGameplayTag InQuestTag, const FQuestObjectiveActivationParams& InParams)
		: FQuestEventBase(InQuestTag), Params(InParams) {}
	FQuestActivationRequestEvent(FGameplayTag InQuestTag, const FQuestObjectiveActivationParams& InParams, bool bInBypassPrerequisites)
		: FQuestEventBase(InQuestTag), Params(InParams), bBypassPrerequisites(bInBypassPrerequisites) {}

	UPROPERTY(BlueprintReadWrite)
	FQuestObjectiveActivationParams Params;

	/**
	 * When true, a Quest starts whatever its prerequisites say, and stops waiting on them if an earlier activation left it
	 * waiting - a deliberate "activate regardless" path (unlock / replay / debug). It makes no difference for a Step, which
	 * starts either way: a Step's prerequisites gate its progress or its completion instead. Default false leaves normal
	 * prerequisite gating intact.
	 */
	UPROPERTY(BlueprintReadWrite)
	bool bBypassPrerequisites = false;
};


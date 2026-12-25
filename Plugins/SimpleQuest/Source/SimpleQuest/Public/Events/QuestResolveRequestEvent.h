// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "NativeGameplayTags.h"
#include "QuestEventBase.h"
#include "Quests/Types/QuestEventPayload.h"
#include "QuestResolveRequestEvent.generated.h"

UE_DECLARE_GAMEPLAY_TAG_EXTERN(Tag_Channel_QuestResolveRequest)

/**
 * Publish on Tag_Channel_QuestResolveRequest to complete a quest from outside the graph and run what its outcome is wired to. This is what
 * USimpleQuestBlueprintLibrary::ResolveQuest publishes. Its comment says what happens to a quest that is running, finished, or not activated yet.
 *
 * The manager handles the request before the publish returns. The history lists the completion with External as its source.
 */
USTRUCT(BlueprintType)
struct SIMPLEQUEST_API FQuestResolveRequestEvent : public FQuestEventBase
{
	GENERATED_BODY()

	FQuestResolveRequestEvent() = default;
	FQuestResolveRequestEvent(FGameplayTag InQuestTag, FGameplayTag InOutcomeTag, bool bInForceForwardActivation)
		: FQuestEventBase(InQuestTag), OutcomeTag(InOutcomeTag), bForceForwardActivation(bInForceForwardActivation) {}
	FQuestResolveRequestEvent(FGameplayTag InQuestTag, FGameplayTag InOutcomeTag, bool bInForceForwardActivation, const FQuestEventPayload& InContext)
		: FQuestEventBase(InQuestTag), OutcomeTag(InOutcomeTag), bForceForwardActivation(bInForceForwardActivation), Context(InContext) {}

	/** The outcome the quest completes with. If it's empty, only what is wired to Any Outcome happens. */
	UPROPERTY(BlueprintReadWrite)
	FGameplayTag OutcomeTag;

	/**
	 * Complete the quest now, without waiting for prerequisites or a hold, even if it was never activated or has already finished. A Blocked
	 * quest still refuses. If no loaded questline has the quest's tag, the outcome is recorded and FQuestEndedEvent goes out, but nothing starts.
	 */
	UPROPERTY(BlueprintReadWrite)
	bool bForceForwardActivation = false;

	/** Optional details from the caller, passed on to FQuestEndedEvent.Payload and to whatever the outcome starts next. */
	UPROPERTY(BlueprintReadWrite)
	FQuestEventPayload Context;
};
// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "NativeGameplayTags.h"
#include "QuestEventBase.h"
#include "QuestDeactivatedEvent.h"
#include "Quests/Types/QuestEventPayload.h"
#include "QuestClearBlockRequestEvent.generated.h"

UE_DECLARE_GAMEPLAY_TAG_EXTERN(Tag_Channel_QuestClearBlockRequest)

/**
 * Publish on Tag_Channel_QuestClearBlockRequest to ask the manager to clear a quest's Blocked state. BP-friendly
 * counterpart to graph-driven ClearBlocked nodes. Manager removes the Blocked WorldState fact and publishes
 * FQuestUnblockedEvent on the quest's tag channel, threading Source through so subscribers can branch on origin.
 * Idempotent: whatever isn't Blocked is skipped without firing the event. Context carries optional
 * attribution (Instigator, CustomData, OriginTag, OriginChain) propagated into FQuestUnblockedEvent.Payload when
 * the clear is applied.
 *
 * Naming a Quest or a Linked Questline unblocks everything inside it too, including a Step that was Blocked on its own.
 * Set bUnblockInnerGraphs=false to unblock only the one you name.
 */
USTRUCT(BlueprintType)
struct SIMPLEQUEST_API FQuestClearBlockRequestEvent : public FQuestEventBase
{
	GENERATED_BODY()

	FQuestClearBlockRequestEvent() = default;
	explicit FQuestClearBlockRequestEvent(FGameplayTag InQuestTag) : FQuestEventBase(InQuestTag) {}
	FQuestClearBlockRequestEvent(FGameplayTag InQuestTag, EDeactivationSource InSource)
		: FQuestEventBase(InQuestTag), Source(InSource) {}
	FQuestClearBlockRequestEvent(FGameplayTag InQuestTag, EDeactivationSource InSource, const FQuestEventPayload& InContext, bool InUnblockInnerGraphs = true)
		: FQuestEventBase(InQuestTag), Source(InSource), Context(InContext), bUnblockInnerGraphs(InUnblockInnerGraphs) {}

	UPROPERTY(BlueprintReadWrite)
	EDeactivationSource Source = EDeactivationSource::External;

	/** Optional attribution payload. Empty default; manager propagates non-empty Context into FQuestUnblockedEvent.Payload. */
	UPROPERTY(BlueprintReadWrite)
	FQuestEventPayload Context;

	/**
	 * Also unblock every Step and Quest inside the one you name, at any depth, even one that was Blocked on its own before. To lock a Step
	 * in a way that survives this, use a prerequisite. Makes no difference for a Step.
	 */
	UPROPERTY(BlueprintReadWrite)
	bool bUnblockInnerGraphs = true;
};
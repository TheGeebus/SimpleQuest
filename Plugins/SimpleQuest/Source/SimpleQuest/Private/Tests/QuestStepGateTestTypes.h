// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Components/QuestGiverComponent.h"
#include "Events/QuestActivatedEvent.h"
#include "Events/QuestActivationFailedEvent.h"
#include "Events/QuestBlockedEvent.h"
#include "Events/QuestDeactivatedEvent.h"
#include "Events/QuestDisabledEvent.h"
#include "Events/QuestEnabledEvent.h"
#include "Events/QuestEndedEvent.h"
#include "Events/QuestEntryRecordedEvent.h"
#include "Events/QuestGiveBlockedEvent.h"
#include "Events/QuestPrereqStatusFlippedEvent.h"
#include "Events/QuestProgressEvent.h"
#include "Events/QuestProgressRefusedEvent.h"
#include "Events/QuestResolutionRecordedEvent.h"
#include "Events/QuestRewardGrantedEvent.h"
#include "Events/QuestStartedEvent.h"
#include "Events/QuestTriggerDeactivatedEvent.h"
#include "Events/QuestTriggerFiredEvent.h"
#include "Events/QuestTriggerResponseEvent.h"
#include "Events/QuestTriggerSatisfiedEvent.h"
#include "Events/QuestUnblockedEvent.h"
#include "Objectives/CountingQuestObjective.h"
#include "Objectives/QuestObjective.h"
#include "Quests/ActivationGroupListenerNode.h"
#include "Quests/ActivationGroupSetterNode.h"
#include "Quests/AddFactNode.h"
#include "Quests/ClearBlockedNode.h"
#include "Quests/DeactivateQuestNode.h"
#include "Quests/PrereqGateNode.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/QuestRewardNode.h"
#include "Quests/SetBlockedNode.h"
#include "Quests/Types/QuestActivationBlocker.h"
#include "Rewards/QuestRewardBase.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "QuestStepGateTestTypes.generated.h"

/**
 * The objective every Step in the step-gate tests runs unless a test asks for the counter below. It never completes on a unit of
 * input - it counts the units that get past the Step's gate and reach it - and completes only when a test calls CompleteNow,
 * which is the shape of an objective that takes its input from a signal, a fact, or a timer rather than a Trigger component.
 *
 * HideDropdown keeps it out of every Step's objective picker, and NotBlueprintable out of the Blueprint parent list. Not
 * wrapped in WITH_DEV_AUTOMATION_TESTS, because UnrealHeaderTool does not evaluate that symbol.
 */
/** An objective class nothing can be made from, for the Step that is given one. */
UCLASS(Abstract, HideDropdown, NotBlueprintable)
class UQuestStepGateTestAbstractObjective : public UQuestObjective
{
	GENERATED_BODY()
};

UCLASS(HideDropdown, NotBlueprintable)
class UQuestStepGateTestObjective : public UQuestObjective
{
	GENERATED_BODY()

public:
	void CompleteNow(const FGameplayTag OutcomeTag, const FQuestObjectiveTriggerContext& Context = FQuestObjectiveTriggerContext(),
		const FQuestObjectiveActivationParams& PassedOn = FQuestObjectiveActivationParams())
	{
		CompleteObjectiveWithOutcome(OutcomeTag, NAME_None, Context, PassedOn);
	}
	void ReportNow()  { ReportProgress(FQuestObjectiveTriggerContext()); }
	bool RequestNow() { return RequestProgress(FQuestObjectiveTriggerContext()); }

	/** The three things an objective tells the framework about a trigger: it refused one, it is done with one, and it counted one. */
	void RefuseTriggerNow() { RefuseTrigger(FGameplayTag(), FQuestObjectiveTriggerContext()); }
	void EndTriggerNow()    { PublishTriggerDeactivation(FGameplayTag(), FQuestObjectiveTriggerContext()); }
	void CountTriggerNow()  { PublishTriggerSatisfied(FQuestObjectiveTriggerContext()); }

	/** Units that got past every gate and reached this objective: trigger fires, and its own input through RequestNow. */
	int32 FiresReceived = 0;

	/** Times the Step stopped this objective before it had finished. */
	int32 Interruptions = 0;

	/** What this objective does about being stopped, for a test where that cleanup reaches back into the quest. */
	TFunction<void()> WhenInterrupted;

	/** The same, for the cleanup it does once it has finished. */
	TFunction<void()> WhenCompleted;

	/** How it was started: Restored if a save brought it back. Unknown until it has been told anything. */
	EQuestActivationProvenance StartedAs = EQuestActivationProvenance::Unknown;

	/** Runs whenever a load brings an objective back, inside its On Objective Activated. For the counter below as well. */
	inline static TFunction<void()> WhenRestored;

	/** Runs whenever one is started any other way, inside its On Objective Activated, for an objective that can finish as it starts. */
	inline static TFunction<void(UQuestStepGateTestObjective&)> WhenStarted;

protected:
	virtual void OnObjectiveActivated_Implementation(const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime) override
	{
		StartedAs = Runtime.Provenance;
		Super::OnObjectiveActivated_Implementation(Authored, Runtime);
		if (StartedAs == EQuestActivationProvenance::Restored) { if (WhenRestored) { WhenRestored(); } }
		else if (WhenStarted) { WhenStarted(*this); }
	}
	virtual void TryCompleteObjective_Implementation(const FQuestObjectiveTriggerContext& InContext) override { ++FiresReceived; }
	virtual void OnObjectiveDeactivated_Implementation() override
	{
		if (GetDeactivationReason() == EQuestObjectiveDeactivationReason::Interrupted)
		{
			++Interruptions;
			if (WhenInterrupted) { WhenInterrupted(); }
		}
		else if (WhenCompleted) { WhenCompleted(); }
		Super::OnObjectiveDeactivated_Implementation();
	}
};

/** The shipped counting objective, with its counting opened up to the tests. Completes with DoneTag once its Step's count is reached. */
UCLASS(HideDropdown, NotBlueprintable)
class UQuestStepGateTestCounter : public UCountingQuestObjective
{
	GENERATED_BODY()

public:
	/** Counts one unit straight away, as an objective that calls Add Progress from its own event does. */
	bool CountNow() { return AddProgress(FQuestObjectiveTriggerContext(), DoneTag); }

	/** Sends one unit through the Step's gate, which counts it if it passes. */
	bool RequestNow(const FQuestObjectiveTriggerContext& InContext) { return RequestProgress(InContext); }

	FGameplayTag DoneTag;

	/** How it was started: Restored if a save brought it back. */
	EQuestActivationProvenance StartedAs = EQuestActivationProvenance::Unknown;

protected:
	virtual void OnObjectiveActivated_Implementation(const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime) override
	{
		StartedAs = Runtime.Provenance;
		Super::OnObjectiveActivated_Implementation(Authored, Runtime);
		if (StartedAs == EQuestActivationProvenance::Restored && UQuestStepGateTestObjective::WhenRestored) { UQuestStepGateTestObjective::WhenRestored(); }
	}
	virtual void TryCompleteObjective_Implementation(const FQuestObjectiveTriggerContext& InContext) override { AddProgress(InContext, DoneTag); }
};

/**
 * Stands in for every utility node, such as Grant Rewards. Each does one piece of work and then passes its activation on. Here the
 * work is whatever the test says, which is how a test does what a subscriber to REWARD GRANTED, say, would do.
 */
UCLASS(HideDropdown, NotBlueprintable)
class UQuestStepGateTestUtility : public UQuestNodeBase
{
	GENERATED_BODY()

	friend class FQuestStepGateTestAccess;

public:
	TFunction<void()> Work;

	// What the tests read back is written from a const function, as every node function is.
	mutable int32 TimesActivated = 0;

	/** The quests its last activation came through, outermost first. Grant Rewards passes these on with every reward. */
	mutable TArray<FGameplayTag> LastOriginChain;

	/** The custom tag that came with it, which a Step's objective can complete with. */
	mutable FGameplayTag LastCustomTag;

	/** Passes its activation on without being activated, as an Activation Group does when it opens. A test gets the call from the manager. */
	void Open(const FQuestNodeCall& Call) const { ForwardActivation(Call); }

protected:
	virtual void ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const override
	{
		++TimesActivated;
		const FQuestObjectiveRuntimeContext Pending = GetPendingActivationContext(Call);
		LastOriginChain = Pending.IncomingParams.OriginChain;
		LastCustomTag = Pending.IncomingParams.CustomTag;
		if (Work) { Work(); }
		ForwardActivation(Call);
	}
};

/** The shipped Prerequisite Gate and the two halves of an Activation Group, opened up so the tests can wire them. */
UCLASS(HideDropdown, NotBlueprintable)
class UQuestStepGateTestGate : public UPrereqGateNode
{
	GENERATED_BODY()

	friend class FQuestStepGateTestAccess;
};

UCLASS(HideDropdown, NotBlueprintable)
class UQuestStepGateTestGroupSetter : public UActivationGroupSetterNode
{
	GENERATED_BODY()

	friend class FQuestStepGateTestAccess;
};

UCLASS(HideDropdown, NotBlueprintable)
class UQuestStepGateTestGroupListener : public UActivationGroupListenerNode
{
	GENERATED_BODY()

	friend class FQuestStepGateTestAccess;
};

/** The shipped Set Blocked and Clear Blocked nodes, opened up the same way. */
UCLASS(HideDropdown, NotBlueprintable)
class UQuestStepGateTestSetBlocked : public USetBlockedNode
{
	GENERATED_BODY()

	friend class FQuestStepGateTestAccess;
};

/** The shipped Deactivate Quest node, opened up the same way. */
UCLASS(HideDropdown, NotBlueprintable)
class UQuestStepGateTestDeactivateQuest : public UDeactivateQuestNode
{
	GENERATED_BODY()

	friend class FQuestStepGateTestAccess;
};

UCLASS(HideDropdown, NotBlueprintable)
class UQuestStepGateTestClearBlocked : public UClearBlockedNode
{
	GENERATED_BODY()

	friend class FQuestStepGateTestAccess;
};

/** The shipped Add Fact and Grant Rewards nodes, likewise. */
UCLASS(HideDropdown, NotBlueprintable)
class UQuestStepGateTestAddFact : public UAddFactNode
{
	GENERATED_BODY()

	friend class FQuestStepGateTestAccess;
};

UCLASS(HideDropdown, NotBlueprintable)
class UQuestStepGateTestRewardNode : public UQuestRewardNode
{
	GENERATED_BODY()

	friend class FQuestStepGateTestAccess;
};

/** A reward that counts how often it is granted, and hands out whatever the test lists. */
UCLASS(HideDropdown, NotBlueprintable)
class UQuestStepGateTestReward : public UQuestRewardBase
{
	GENERATED_BODY()

public:
	/** What the test can see of a grant. A grant runs on a copy, so this is kept outside the object, under a number every copy carries. */
	struct FSeen
	{
		int32 Times = 0;
		int32 OwnCountAfterLastGrant = 0;
		bool bHadAWorld = false;
		EObjectFlags Flags = RF_NoFlags;
		TWeakObjectPtr<UObject> OwnedBy;
	};

	UQuestStepGateTestReward() { static int32 Last = 0; SeenUnder = ++Last; }

	int32 TimesGranted() const { return AllSeen().FindRef(SeenUnder).Times; }
	FSeen Seen() const         { return AllSeen().FindRef(SeenUnder); }

	void AddModifier(UQuestRewardModifier* Modifier) { Modifiers.Add(Modifier); }

	/** Each one is a REWARD GRANTED on that tag, every time this is granted. */
	UPROPERTY()
	TArray<FGameplayTag> HandsOut;

	/** A variable a reward keeps for itself: it adds one each time it is granted. */
	UPROPERTY()
	int32 OwnCount = 0;

	UPROPERTY()
	int32 SeenUnder = 0;

protected:
	/** Advertises what it hands out, one preview for each. */
	virtual TArray<FQuestRewardPreview> DescribeReward_Implementation(AActor* Viewer) const override
	{
		TArray<FQuestRewardPreview> Previews;
		for (const FGameplayTag& Kind : HandsOut) { Previews.AddDefaulted_GetRef().RewardType = Kind; }
		return Previews;
	}

	virtual void TryGrantReward_Implementation(const FQuestRewardActivationContext& Incoming) override
	{
		FSeen& Mine = AllSeen().FindOrAdd(SeenUnder);
		++Mine.Times;
		Mine.OwnCountAfterLastGrant = ++OwnCount;
		Mine.bHadAWorld = GetWorld() != nullptr;
		Mine.OwnedBy = GetOuter();
		Mine.Flags = GetFlags();
		for (const FGameplayTag& Kind : HandsOut) { DeliverReward(Kind, FInstancedStruct()); }
	}

private:
	static TMap<int32, FSeen>& AllSeen() { static TMap<int32, FSeen> Map; return Map; }
};

/**
 * Records what the bus tells one Step's subscribers, in the order it arrives. The bus holds listeners as weak UObject
 * pointers, so this has to be a UObject; its handlers need no UFUNCTION. The fixture subscribes the handlers every test
 * needs; a test that listens for more subscribes them itself, so the sequence the other tests assert stays as it was.
 */
UCLASS()
class UQuestStepGateTestListener : public UObject
{
	GENERATED_BODY()

public:
	void OnProgressRefused(FGameplayTag Channel, const FQuestProgressRefusedEvent& Event)
	{
		for (const FQuestActivationBlocker& Blocker : Event.Blockers) { RefusalReasons.Add(Blocker.Reason); }
		Sequence.Add(TEXT("ProgressRefused"));
	}
	void OnActivationFailed(FGameplayTag Channel, const FQuestActivationFailedEvent& Event)
	{
		ActivationFailureReasons.Add(Event.Reason);
		ActivationFailureInstigators.Add(Event.Payload.Instigator.Get());
		Sequence.Add(TEXT("ActivationFailed"));
		if (AnswerActivationFailed) { AnswerActivationFailed(); }
	}
	void OnGiveBlocked(FGameplayTag Channel, const FQuestGiveBlockedEvent& Event)
	{
		for (const FQuestActivationBlocker& Blocker : Event.Blockers) { GiveRefusalReasons.Add(Blocker.Reason); }
		Sequence.Add(TEXT("GiveBlocked"));
	}
	void OnActivated(FGameplayTag Channel, const FQuestActivatedEvent& Event)
	{
		ActivatedStatuses.Add(Event.PrereqStatus);
		Sequence.Add(TEXT("Activated"));
		if (AnswerActivated) { AnswerActivated(); }
	}
	void OnProgress(FGameplayTag Channel, const FQuestProgressEvent& Event)
	{
		ProgressTriggers.Add(Event.Payload.CompletionTrigger.OriginatingTriggerComponent);
		Sequence.Add(TEXT("Progress"));
		if (AnswerProgress) { AnswerProgress(); }
	}
	void OnPrereqStatusFlipped(FGameplayTag Channel, const FQuestPrereqStatusFlippedEvent& Event)
	{
		Hear(Event.PrereqStatus.bSatisfied ? TEXT("PrereqsMet") : TEXT("PrereqsUnmet"));
	}
	void OnEnabled(FGameplayTag Channel, const FQuestEnabledEvent& Event)     { Sequence.Add(TEXT("Enabled")); }
	void OnDisabled(FGameplayTag Channel, const FQuestDisabledEvent& Event)   { Sequence.Add(TEXT("Disabled")); }
	void OnStarted(FGameplayTag Channel, const FQuestStartedEvent& Event)     { Sequence.Add(TEXT("Started")); }
	void OnBlocked(FGameplayTag Channel, const FQuestBlockedEvent& Event)     { Sequence.Add(TEXT("Blocked")); }
	void OnUnblocked(FGameplayTag Channel, const FQuestUnblockedEvent& Event) { Sequence.Add(TEXT("Unblocked")); }
	void OnEnded(FGameplayTag Channel, const FQuestEndedEvent& Event)
	{
		Completions.Add(Event);
		Sequence.Add(TEXT("Ended"));
	}

	/** For a test that follows several quests at once: each entry says which quest it is about, as in "Chapter Ended". */
	void OnNamedActivated(FGameplayTag Channel, const FQuestActivatedEvent& Event)     { Hear(NameOf(Channel) + TEXT(" Activated")); }
	void OnNamedStarted(FGameplayTag Channel, const FQuestStartedEvent& Event)         { Hear(NameOf(Channel) + TEXT(" Started")); }
	void OnNamedDeactivated(FGameplayTag Channel, const FQuestDeactivatedEvent& Event) { Hear(NameOf(Channel) + TEXT(" Deactivated")); }
	void OnNamedBlocked(FGameplayTag Channel, const FQuestBlockedEvent& Event)         { Hear(NameOf(Channel) + TEXT(" Blocked")); }
	void OnNamedUnblocked(FGameplayTag Channel, const FQuestUnblockedEvent& Event)     { Hear(NameOf(Channel) + TEXT(" Unblocked")); }
	void OnNamedEnabled(FGameplayTag Channel, const FQuestEnabledEvent& Event)         { Hear(NameOf(Channel) + TEXT(" Enabled")); }
	void OnNamedDisabled(FGameplayTag Channel, const FQuestDisabledEvent& Event)       { Hear(NameOf(Channel) + TEXT(" Disabled")); }
	void OnNamedEnded(FGameplayTag Channel, const FQuestEndedEvent& Event)
	{
		Completions.Add(Event);
		Hear(NameOf(Channel) + TEXT(" Ended"));
	}

	/** Counted rather than put in Sequence, because these are about the quest's history and not its lifecycle. */
	void OnEntryRecorded(FGameplayTag Channel, const FQuestEntryRecordedEvent& Event) { ++EntriesRecorded.FindOrAdd(Event.GetQuestTag()); }

	void OnNamedResolutionRecorded(FGameplayTag Channel, const FQuestResolutionRecordedEvent& Event) { Hear(NameOf(Channel) + TEXT(" Recorded")); }
	void OnNamedEntryRecorded(FGameplayTag Channel, const FQuestEntryRecordedEvent& Event) { Hear(NameOf(Channel) + TEXT(" Entered")); }
	void OnNamedProgress(FGameplayTag Channel, const FQuestProgressEvent& Event)           { Hear(NameOf(Channel) + TEXT(" Progress")); }

	/** What an objective tells the framework about a trigger. Progress has a response of its own, which is named apart from a refusal. */
	void OnTriggerResponded(FGameplayTag Channel, const FQuestTriggerResponseEvent& Event)
	{
		Sequence.Add(Event.Resolution == EQuestTriggerResolution::Refused ? TEXT("TriggerRefused") : TEXT("TriggerResponded"));
	}
	void OnTriggerDeactivated(FGameplayTag Channel, const FQuestTriggerDeactivatedEvent& Event) { Sequence.Add(TEXT("TriggerDeactivated")); }

	/** A Trigger component's fire, heard on whichever tag a test listens on. */
	void OnTriggerFired(FGameplayTag Channel, const FQuestTriggerFiredEvent& Event) { ++TriggerFiresHeard; }
	int32 TriggerFiresHeard = 0;
	void OnTriggerSatisfied(FGameplayTag Channel, const FQuestTriggerSatisfiedEvent& Event)     { Sequence.Add(TEXT("TriggerSatisfied")); }
	void OnNamedRewardGranted(FGameplayTag Channel, const FQuestRewardGrantedEvent& Event) { Hear(NameOf(Event.Grant.RewardType) + TEXT(" Granted")); }
	void OnNamedPrereqStatusFlipped(FGameplayTag Channel, const FQuestPrereqStatusFlippedEvent& Event)
	{
		Hear(NameOf(Channel) + (Event.PrereqStatus.bSatisfied ? TEXT(" PrereqsMet") : TEXT(" PrereqsUnmet")));
	}

	/** For a test about the custom tag an event carries: each entry is the event and the last part of that tag, as in "Started Other". */
	void OnTaggedActivated(FGameplayTag Channel, const FQuestActivatedEvent& Event)               { HearTagged(TEXT("Activated"), Event.Payload); }
	void OnTaggedEnabled(FGameplayTag Channel, const FQuestEnabledEvent& Event)                   { HearTagged(TEXT("Enabled"), Event.Payload); }
	void OnTaggedStarted(FGameplayTag Channel, const FQuestStartedEvent& Event)                   { HearTagged(TEXT("Started"), Event.Payload); }
	void OnTaggedDeactivated(FGameplayTag Channel, const FQuestDeactivatedEvent& Event)           { HearTagged(TEXT("Deactivated"), Event.Payload); }
	void OnTaggedActivationFailed(FGameplayTag Channel, const FQuestActivationFailedEvent& Event) { HearTagged(TEXT("ActivationFailed"), Event.Payload); }
	void HearTagged(const TCHAR* EventName, const FQuestEventPayload& Payload)
	{
		TaggedEvents.Add(FString(EventName) + TEXT(" ") + (Payload.CustomTag.IsValid() ? NameOf(Payload.CustomTag) : FString(TEXT("none"))));
	}
	TArray<FString> TaggedEvents;

	/** What a Quest Giver Component tells its owner. Its delegates are dynamic, so these do need to be UFUNCTIONs. */
	UFUNCTION()
	void OnGiven(FGameplayTag QuestTag, FQuestEventPayload Payload) { Hear(NameOf(QuestTag) + TEXT(" Given")); }
	UFUNCTION()
	void OnGiveRefused(FGameplayTag QuestTag, const TArray<FQuestActivationBlocker>& Blockers) { Hear(NameOf(QuestTag) + TEXT(" Refused")); }
	UFUNCTION()
	void OnGiveAvailabilityChanged(FGiveAvailabilityChange Change)
	{
		AvailabilityReasons.Add(Change.Reason);
		for (const FGameplayTag& Quest : Change.NewlyEnabled)     { Hear(NameOf(Quest) + TEXT(" Available")); }
		for (const FGameplayTag& Quest : Change.NewlyUnavailable) { Hear(NameOf(Quest) + TEXT(" Unavailable")); }
	}

	/** Facts aren't put in Sequence. They only run WhateverHappens, for a test that has to act at every one of them. */
	void OnFactAdded(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event)     { if (WhateverHappens) { WhateverHappens(NameOf(Event.StateTag) + TEXT(" added")); } }
	void OnFactRemoved(FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event) { if (WhateverHappens) { WhateverHappens(NameOf(Event.StateTag) + TEXT(" removed")); } }

	/** Runs inside the callback of every named event and every fact, with what happened. */
	TFunction<void(const FString&)> WhateverHappens;

	int32 RefusalsFor(const EQuestActivationBlocker Reason) const           { return CountOf(RefusalReasons, Reason); }
	int32 GiveRefusalsFor(const EQuestActivationBlocker Reason) const       { return CountOf(GiveRefusalReasons, Reason); }
	int32 ActivationFailuresFor(const EQuestActivationBlocker Reason) const { return CountOf(ActivationFailureReasons, Reason); }

	int32 Count(const TCHAR* EventName) const
	{
		int32 Total = 0;
		for (const FString& Each : Sequence) { if (Each == EventName) { ++Total; } }
		return Total;
	}

	FString SequenceText() const { return FString::Join(Sequence, TEXT(", ")); }

	TArray<EQuestActivationBlocker> RefusalReasons;
	TArray<EQuestActivationBlocker> GiveRefusalReasons;
	TArray<EQuestActivationBlocker> ActivationFailureReasons;
	TArray<FString> Sequence;

	/** The reason each availability change from a Quest Giver Component carried, in the order they arrived. */
	TArray<EGiveAvailabilityChangeReason> AvailabilityReasons;

	/** ENTRY RECORDED events, by quest. */
	TMap<FGameplayTag, int32> EntriesRecorded;

	/** Every COMPLETED event, in the order they arrived. */
	TArray<FQuestEndedEvent> Completions;

	/** The prerequisite status each ACTIVATED carried, in the order they arrived. */
	TArray<FQuestPrereqStatus> ActivatedStatuses;

	/** Runs inside the ACTIVATED callback, for a test that answers the offer on the spot. */
	TFunction<void()> AnswerActivated;

	/** The Trigger component each PROGRESS credits, in the order they arrived. Null when the objective's own input made it. */
	TArray<TWeakObjectPtr<UActorComponent>> ProgressTriggers;

	/** Runs inside the PROGRESS callback, for a test that acts before the objective goes on to complete. */
	TFunction<void()> AnswerProgress;

	/** The instigator each ACTIVATION FAILED named, in the order they arrived. */
	TArray<TWeakObjectPtr<AActor>> ActivationFailureInstigators;

	/** Runs inside the ACTIVATION FAILED callback, for a test that acts on a refusal on the spot. */
	TFunction<void()> AnswerActivationFailed;

	/**
	 * What a test does about a named event, or about "PrereqsMet", listed under the entry that event adds to Sequence. It runs inside
	 * the event's callback, and only the first time, so an answer that starts the same quest again doesn't set itself off.
	 */
	TMap<FString, TFunction<void()>> Answers;

	/** What the tests call a quest: the last part of its tag. */
	static FString NameOf(const FGameplayTag& QuestTag)
	{
		const FString FullName = QuestTag.ToString();
		FString Path, Name;
		return FullName.Split(TEXT("."), &Path, &Name, ESearchCase::CaseSensitive, ESearchDir::FromEnd) ? Name : FullName;
	}

private:
	void Hear(const FString& Entry)
	{
		Sequence.Add(Entry);
		if (WhateverHappens) { WhateverHappens(Entry); }
		TFunction<void()> Answer;
		if (Answers.RemoveAndCopyValue(Entry, Answer)) { Answer(); }
	}


	static int32 CountOf(const TArray<EQuestActivationBlocker>& Reasons, const EQuestActivationBlocker Reason)
	{
		int32 Total = 0;
		for (const EQuestActivationBlocker Each : Reasons) { if (Each == Reason) { ++Total; } }
		return Total;
	}
};


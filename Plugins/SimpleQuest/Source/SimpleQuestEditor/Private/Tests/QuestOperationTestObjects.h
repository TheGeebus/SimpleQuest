// SPDX-License-Identifier: MIT
#pragma once

#include "Events/QuestEndedEvent.h"
#include "Events/QuestDeactivatedEvent.h"
#include "Events/QuestTriggerDeactivatedEvent.h"
#include "Components/QuestGiverComponent.h"
#include "Events/QuestBlockedEvent.h"
#include "Events/QuestProgressEvent.h"
#include "Events/QuestResolutionRecordedEvent.h"
#include "Events/QuestStartedEvent.h"
#include "GameplayTagContainer.h"
#include "Objectives/CountingQuestObjective.h"
#include "Nodes/QuestlineNode_Step.h"
#include "Quests/Quest.h"
#include "QuestOperationTestObjects.generated.h"

struct FWorldStateFactAddedEvent;
struct FWorldStateFactRemovedEvent;
struct FQuestGivenEvent;
struct FQuestUnblockedEvent;

UCLASS(Transient)
class UQuestEditingProgressObserver : public UObject
{
	GENERATED_BODY()
public:
	TFunction<void()> OnDirect;
	int32 StepProgress = 0, StepRefusal = 0, StepDeactivation = 0, StepSatisfaction = 0;
	UFUNCTION()
	void OnStepProgress(UQuestStep* Step, FQuestObjectiveTriggerContext Context) { ++StepProgress; }
	UFUNCTION()
	void OnStepRefused(UQuestStep* Step, FGameplayTag Reason, FQuestObjectiveTriggerContext Context) { ++StepRefusal; }
	UFUNCTION()
	void OnStepDeactivated(UQuestStep* Step, FGameplayTag Outcome, FQuestObjectiveTriggerContext Context) { ++StepDeactivation; }
	UFUNCTION()
	void OnStepSatisfied(UQuestStep* Step, FQuestObjectiveTriggerContext Context) { ++StepSatisfaction; }
	int32 DirectProgress = 0, Refusals = 0, Deactivations = 0, Satisfied = 0;
	void Watch(UQuestObjective& Objective)
	{
		Objective.OnQuestObjectiveProgress.AddDynamic(this, &UQuestEditingProgressObserver::OnDirectProgress);
		Objective.OnQuestObjectiveRefused.AddDynamic(this, &UQuestEditingProgressObserver::OnRefused);
		Objective.OnQuestObjectiveTriggerDeactivation.AddDynamic(this, &UQuestEditingProgressObserver::OnDeactivated);
		Objective.OnQuestObjectiveTriggerSatisfied.AddDynamic(this, &UQuestEditingProgressObserver::OnSatisfied);
	}
	UFUNCTION()
	void OnDirectProgress(FQuestObjectiveTriggerContext Context) { ++DirectProgress; if (OnDirect) OnDirect(); }
	UFUNCTION()
	void OnRefused(FGameplayTag Reason, FQuestObjectiveTriggerContext Context) { ++Refusals; }
	UFUNCTION()
	void OnDeactivated(FGameplayTag Outcome, FQuestObjectiveTriggerContext Context) { ++Deactivations; }
	UFUNCTION()
	void OnSatisfied(FQuestObjectiveTriggerContext Context) { ++Satisfied; }

	int32 Reports = 0;
	FQuestEventPayload Progress;
	TFunction<void()> OnProgress;

	void Observe(FGameplayTag, const FQuestProgressEvent& Event)
	{
		++Reports;
		Progress = Event.Payload;
		if (OnProgress) OnProgress();
	}
};

UCLASS(Transient)
class UQuestEditingStartObserver : public UObject
{
	GENERATED_BODY()
public:
	TFunction<void()> FirstStart;
	TFunction<void()> OnAvailability;
	UFUNCTION()
	void OnOffersChanged(FGiveAvailabilityChange Change)
	{
		++OffersChanged;
		auto Action = MoveTemp(OnAvailability);
		if (Action) Action();
	}
	UFUNCTION()
	void OnObservedActivation(FGameplayTag Tag, FGameplayTag Channel, FQuestEventPayload Payload, FQuestPrereqStatus Status) { RunOnce(); }

	int32 Starts = 0;
	int32 OffersChanged = 0;
	UFUNCTION()
	void OnObservedStart(FGameplayTag Tag, FGameplayTag Channel, FQuestEventPayload Payload, AActor* Giver) { ++Starts; RunOnce(); }
	TArray<FGameplayTag> AddedFacts;
	TArray<FGameplayTag> RemovedFacts;
	TArray<TPair<FGameplayTag, TWeakObjectPtr<AActor>>> QuestGives;
	TFunction<void(const FQuestGivenEvent&)> OnGiveRequest;

	UFUNCTION()
	void OnQuestGiven(FGameplayTag Tag, FQuestEventPayload Payload)
	{
		QuestGives.Emplace(Tag, Payload.Instigator);
		RunOnce();
	}

	void ObserveGiveRequest(FGameplayTag, const FQuestGivenEvent& Event)
	{
		if (OnGiveRequest) OnGiveRequest(Event);
	}

	UFUNCTION()
	void OnFactAdded(FGameplayTag Fact, bool bCatchUp) { AddedFacts.Add(Fact); RunOnce(); }

	UFUNCTION()
	void OnFactRemoved(FGameplayTag Fact) { RemovedFacts.Add(Fact); }

	void CancelAtDeactivation(FGameplayTag, const FQuestDeactivatedEvent&) { RunOnce(); }
	FQuestDeactivatedEvent LastDeactivation;
	void ObserveDeactivation(FGameplayTag, const FQuestDeactivatedEvent& Event) { LastDeactivation = Event; }

	FQuestEventPayload LastStarted;
	void Observe(FGameplayTag, const FQuestStartedEvent& Event)
	{
		LastStarted = Event.Payload;
		++Starts;
		RunOnce();
	}

	UFUNCTION()
	void OnTriggerRemoved(FGameplayTag Tag, FGameplayTag Channel, FQuestTriggerDeactivatedEvent Event) { RunOnce(); }
	int32 TriggerFeedback = 0;
	void CountFeedback(FGameplayTag, const FInstancedStruct&) { ++TriggerFeedback; }

	int32 EndCount = 0, DirectEnds = 0;
	FGameplayTag OutcomeReceived;
	FName RouteReceived;
	TFunction<void()> OnDirectEnd;
	UFUNCTION()
	void Completed(FGameplayTag Outcome, FName Path)
	{
		++DirectEnds;
		OutcomeReceived = Outcome;
		RouteReceived = Path;
		if (OnDirectEnd) OnDirectEnd();
	}
	void ObserveEnded(FGameplayTag, const FQuestEndedEvent&)
	{
		++EndCount;
		RunOnce();
	}

	void ObserveResolution(FGameplayTag, const FQuestResolutionRecordedEvent&)
	{
		RunOnce();
	}

	void ObserveFact(FGameplayTag, const FWorldStateFactAddedEvent&)
	{
		RunOnce();
	}

	void ObserveFactRemoved(FGameplayTag, const FWorldStateFactRemovedEvent&)
	{
		RunOnce();
	}

	void ObserveBlocked(FGameplayTag, const FQuestBlockedEvent&)
	{
		RunOnce();
	}

	void ObserveUnblocked(FGameplayTag, const FQuestUnblockedEvent&)
	{
		RunOnce();
	}

private:
	void RunOnce()
	{
		auto Action = MoveTemp(FirstStart);
		if (Action) Action();
	}
};

UCLASS(Transient)
class UQuestLegacyOfferProbe : public UQuestGiverComponent
{
	GENERATED_BODY()
public:
	void Assign(const FGameplayTagContainer& Tags) { QuestTagsToGive = Tags; }
};

UCLASS(Transient)
class UQuestEditingObjectiveProbe : public UCountingQuestObjective
{
	GENERATED_BODY()
public:
	// T01. Existing C++ subclasses forward the object initializer to the counter.
	explicit UQuestEditingObjectiveProbe(const FObjectInitializer& Init = FObjectInitializer::Get()) : Super(Init) {}

	static inline int32 Activations = 0;
	int32 ReceivedCount = INDEX_NONE;
	virtual TArray<FGameplayTag> GetPossibleOutcomes() const override
	{
		return { FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")) };
	}
	mutable TFunction<void()> OnCapture;
	virtual FSimpleQuestObjectiveSaveState CaptureObjectiveState_Implementation() const override
	{
		auto Notify = MoveTemp(OnCapture);
		if (Notify) Notify();
		return Super::CaptureObjectiveState_Implementation();
	}
	static inline TFunction<void()> OnNextRestore;
	TFunction<void()> OnCompletedDeactivation;
	TFunction<void()> OnInterruptedDeactivation;
	int32 CompletionHooks = 0;
	int32 Interruptions = 0;
	void SetPolicy(EQuestProgressPolicy Value) { ProgressPolicy = Value; }
	void SetTarget(UObject* Target, bool Enabled) { EnableTargetObject(Target, Enabled); }
	TArray<bool> TargetTransitions;
	TFunction<void(UObject*, bool)> ApplyTarget;
	TFunction<void()> OnTargetReleased;
	TWeakObjectPtr<UObject> LastTarget;
	UFUNCTION()
	void RecordTarget(UObject* Target, bool Enabled)
	{
		LastTarget = Target;
		if (ApplyTarget) ApplyTarget(Target, Enabled);
		TargetTransitions.Add(Enabled);
		if (!Enabled && OnTargetReleased) { auto Release = MoveTemp(OnTargetReleased); Release(); }
	}

	TFunction<void()> OnPart;
	UFUNCTION()
	void PartFinished(FGameplayTag Outcome, FName Path) { if (OnPart) OnPart(); }

	int32 Triggers = 0;
	TFunction<void()> OnTriggered;
	virtual void TryCompleteObjective_Implementation(const FQuestObjectiveTriggerContext&) override
	{
		++Triggers;
		if (OnTriggered) OnTriggered();
	}
	void PublishObservations(FGameplayTag Reason)
	{
		ReportProgress({});
		RefuseTrigger(Reason, {});
		PublishTriggerDeactivation(Reason, {});
		PublishTriggerSatisfied({});
	}
	bool CompleteByAddingProgress(FGameplayTag Outcome) { return AddProgress({}, Outcome, 1); }

	virtual void OnObjectiveActivated_Implementation(const FQuestObjectiveAuthoredConfig& Authored,
		const FQuestObjectiveRuntimeContext& Runtime) override
	{
		++Activations;
		ReceivedCount = Runtime.IncomingParams.Config.NumElementsRequired;
		Super::OnObjectiveActivated_Implementation(Authored, Runtime);
		if (Runtime.Provenance == EQuestActivationProvenance::Restored)
		{
			auto Action = MoveTemp(OnNextRestore);
			if (Action) Action();
		}
	}

	virtual void OnObjectiveDeactivated_Implementation() override
	{
		// Observe every call, including a duplicate after a one-shot callback was consumed.
		if (GetDeactivationReason() == EQuestObjectiveDeactivationReason::Completed) ++CompletionHooks;
		if (GetDeactivationReason() == EQuestObjectiveDeactivationReason::Completed && OnCompletedDeactivation)
		{
			auto Notify = MoveTemp(OnCompletedDeactivation);
			Notify();
		}
		if (GetDeactivationReason() == EQuestObjectiveDeactivationReason::Interrupted)
		{
			++Interruptions;
			auto Notify = MoveTemp(OnInterruptedDeactivation);
			if (Notify) Notify();
		}
		Super::OnObjectiveDeactivated_Implementation();
	}
};

UCLASS()
class UQuestRemovalSubscriber final : public UQuest
{
    GENERATED_BODY()
protected:
    virtual bool UseSymmetricPrereqSubscription() const override { return true; }
};

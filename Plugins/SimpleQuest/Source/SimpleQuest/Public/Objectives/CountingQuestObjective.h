// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Objectives/QuestObjective.h"
#include "CountingQuestObjective.generated.h"

/**
 * Objective subclass that provides a built-in counter (CurrentElements / MaxElements). Initializes MaxElements from
 * the Step's authored NumElementsRequired plus any the caller contributes at activation.
 *
 * Designers have two paths:
 *   - AddProgress: one-call convenience - asks the Step, counts, reports progress, and completes at the threshold.
 *   - SetCurrentElements + explicit CompleteObjectiveWithOutcome: manual control.
 *
 * Non-counting objectives (binary triggers, multi-counter, phase-based) should inherit from UQuestObjective directly and
 * use ReportProgress for custom progress semantics.
 */
UCLASS(Blueprintable)
class SIMPLEQUEST_API UCountingQuestObjective : public UQuestObjective
{
    GENERATED_BODY()

public:
    
    /**
     * Sets the count and calls ReportProgress when the value changes. Refused while the Step is Blocked, like AddProgress. Unmet
     * prerequisites don't refuse it under either Gate setting, and reaching MaxElements this way doesn't complete the objective.
     */
    UFUNCTION(BlueprintCallable)
    void SetCurrentElements(const int32 NewAmount);
    
    /** Completes the objective if its count is reached. AddProgress does this after PROGRESS, and so does loading a save made during it. */
    void FinishCount(FGameplayTag OutcomeTag, const FQuestObjectiveTriggerContext& Context);

    virtual FSimpleQuestObjectiveSaveState CaptureObjectiveState_Implementation() const override;
    virtual void RestoreObjectiveState_Implementation(const FSimpleQuestObjectiveSaveState& State) override;
    
protected:
    virtual void OnObjectiveActivated_Implementation(const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime) override;

    /**
     * Counts Amount units: adds them to CurrentElements, reports progress, and completes with OutcomeTag once MaxElements is
     * reached. Asks the Step before counting, by the same rules as RequestProgress, so it's safe to call from any input. When
     * the Step refuses, the count stays where it is and Progress Refused says why.
     *
     * @return true if the objective completed.
     */
    UFUNCTION(BlueprintCallable, Category = "Quest|Objectives")
    bool AddProgress(const FQuestObjectiveTriggerContext& InContext, FGameplayTag OutcomeTag, int32 Amount = 1);

private:
    UPROPERTY(VisibleAnywhere, BlueprintReadWrite, meta = (AllowPrivateAccess = true), Category = Targets)
    int32 MaxElements = 0;

    UPROPERTY(VisibleAnywhere, BlueprintReadWrite, meta = (AllowPrivateAccess = true), Category = Targets)
    int32 CurrentElements = 0;

public:
    FORCEINLINE int32 GetMaxElements() const { return MaxElements; }
    FORCEINLINE int32 GetCurrentElements() const { return CurrentElements; }
};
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
 *   - AddProgress: one-call convenience — increments, checks threshold, fires progress or completion.
 *   - SetCurrentElements + explicit ReportProgress/CompleteObjectiveWithOutcome: manual control.
 *
 * Non-counting objectives (binary triggers, multi-counter, phase-based) should inherit from UQuestObjective directly and
 * use ReportProgress for custom progress semantics.
 */
UCLASS(Blueprintable)
class SIMPLEQUEST_API UCountingQuestObjective : public UQuestObjective
{
    GENERATED_BODY()

public:
    
    UCountingQuestObjective(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

    /** Calls ReportProgress when the value changes. */
    UFUNCTION(BlueprintCallable)
    void SetCurrentElements(const int32 NewAmount);
    
	virtual FSimpleQuestObjectiveSaveState CaptureObjectiveState_Implementation() const override;
    virtual void RestoreObjectiveState_Implementation(const FSimpleQuestObjectiveSaveState& State) override;
    
protected:
    virtual void OnObjectiveActivated_Implementation(const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime) override;

    /**
     * Increments CurrentElements by Amount, then either completes (if threshold met) or reports progress. Fires exactly
     * one event — never both. Returns true if the objective completed.
     */
    UFUNCTION(BlueprintCallable, Category = "Quest|Objectives")
    bool AddProgress(const FQuestObjectiveTriggerContext& InContext, FGameplayTag OutcomeTag, int32 Amount = 1);

private:
    // Preserve ordinary variable assignment: no threshold, clamp or progress notification.
    UFUNCTION(BlueprintSetter)
    void AssignMaxElements(int32 Value);

    UFUNCTION(BlueprintSetter)
    void AssignCurrentElements(int32 Value);

    void AssignCounterField(int32& Field, int32 Value);

    UPROPERTY(VisibleAnywhere, BlueprintSetter=AssignMaxElements, meta = (AllowPrivateAccess = true), Category = Targets)
    int32 MaxElements = 0;

    UPROPERTY(VisibleAnywhere, BlueprintSetter=AssignCurrentElements, meta = (AllowPrivateAccess = true), Category = Targets)
    int32 CurrentElements = 0;

public:
    FORCEINLINE int32 GetMaxElements() const { return MaxElements; }
    FORCEINLINE int32 GetCurrentElements() const { return CurrentElements; }
};
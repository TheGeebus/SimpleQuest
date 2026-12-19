// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "QuestNodeBase.h"
#include "Types/QuestObjectiveActivationParams.h"
#include "Types/QuestObjectiveTriggerContext.h"
#include "Types/QuestStepEnums.h"
#include "QuestStep.generated.h"

class UQuestObjective;
class UQuestObjectiveConfig;

/**
 * Concrete leaf node. Hosts a single UQuestObjective and the target data required to fulfil it. Replaces FQuestStep
 * once the unified graph model is fully in place.
 */
UCLASS(Blueprintable)
class SIMPLEQUEST_API UQuestStep : public UQuestNodeBase
{
	GENERATED_BODY()

	friend class FQuestlineGraphCompiler; 
	friend class UQuestManagerSubsystem;
	friend class UQuestObjective;

public:
	DECLARE_DYNAMIC_DELEGATE_TwoParams(FOnNodeProgress, UQuestStep*, Step, FQuestObjectiveTriggerContext, ProgressData);
	FOnNodeProgress OnNodeProgress;

	DECLARE_DYNAMIC_DELEGATE_ThreeParams(FOnNodeRefused, UQuestStep*, Step, FGameplayTag, RefusalReason, FQuestObjectiveTriggerContext, TriggerContext);
		
	/**
	 * Extension notification. The manager publishes the refusal on the step tag separately.
	 */
	FOnNodeRefused OnNodeRefused;

	DECLARE_DYNAMIC_DELEGATE_ThreeParams(FOnNodeTriggerDeactivation, UQuestStep*, Step, FGameplayTag, OutcomeTag, FQuestObjectiveTriggerContext, FinalContext);
	
	/**
	 * Extension notification for manual deactivation. The manager handles completion and interruption.
	 */
	FOnNodeTriggerDeactivation OnNodeTriggerDeactivation;

	DECLARE_DYNAMIC_DELEGATE_TwoParams(FOnNodeTriggerSatisfied, UQuestStep*, Step, FQuestObjectiveTriggerContext, Context);

	/**
	 * Extension notification for per-actor satisfaction. The manager publishes FQuestTriggerSatisfiedEvent separately.
	 */
	FOnNodeTriggerSatisfied OnNodeTriggerSatisfied;
	
	virtual void Activate(FGameplayTag InContextualTag) override;

	virtual bool IsStepNode() const override { return true; }
	
	/**
	 * Save-restore replay. Rebuilds the live objective from a saved activation snapshot WITHOUT firing the lifecycle
	 * (no OnNodeStarted, so no SetQuestLive / lifecycle events / entry record - those fired at the original start and
	 * were restored in bulk). Stamps EQuestActivationProvenance::Restored on the runtime context so the objective can
	 * distinguish a load from a fresh start. Called by UQuestManagerSubsystem::RestoreQuestlineGraph for each Step the
	 * restored WorldState marks Live. IncomingParams is the caller's saved runtime input (FQuestEntryArrival::
	 * ActivationParamsSnapshot); the Step's authored config re-derives here from its own UPROPERTYs.
	 */
	void RestoreObjective(const FQuestObjectiveActivationParams& IncomingParams, FGameplayTag InContextualTag);

private:
	bool RestoreObjectiveRuntime(const FQuestObjectiveRuntimeContext& Runtime, FGameplayTag InContextualTag);

    // The public single-cast delegates belong to extensions. Rebinding one cannot unhook the manager.
    FOnNodeProgress OwnerOnNodeProgress;
    FOnNodeRefused OwnerOnNodeRefused;
    FOnNodeTriggerDeactivation OwnerOnNodeTriggerDeactivation;
    FOnNodeTriggerSatisfied OwnerOnNodeTriggerSatisfied;

protected:
	virtual void ActivateInternal(FGameplayTag InContextualTag) override;
	virtual void DeactivateInternal(FGameplayTag InContextualTag) override;
	virtual void ResetTransientState() override;
	virtual void EndRun() override;
	
	/** The objective that defines how this step is completed. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly)
	TSoftClassPtr<UQuestObjective> QuestObjective;

	UPROPERTY(EditDefaultsOnly, BlueprintReadWrite)
	TSet<TSoftObjectPtr<AActor>> TargetActors;

	UPROPERTY(EditDefaultsOnly, BlueprintReadWrite)
	TSet<TSoftClassPtr<AActor>> TargetClasses;
	
	UPROPERTY(EditDefaultsOnly, BlueprintReadWrite)
	int32 NumberOfElements = 0;

	/**
	 * Designer-attached "blank slate" config for this Step's objective - the authored-side analog of the runtime
	 * CustomData instanced struct. Point it at a UQuestObjectiveConfig subclass asset holding whatever typed
	 * configuration the objective wants; the objective casts it on read. The picker filters to UQuestObjectiveConfig
	 * and its descendants.
	 */
	UPROPERTY(EditDefaultsOnly, BlueprintReadWrite)
	TSoftObjectPtr<UQuestObjectiveConfig> ConfigAsset;

	UPROPERTY(VisibleDefaultsOnly, BlueprintReadOnly)
	EPrerequisiteGateMode PrerequisiteGateMode = EPrerequisiteGateMode::GatesProgression;

	/**
	 * Container chain ordered innermost → outermost. Compile-time populated by FQuestlineGraphCompiler::
	 * ComputeContainerReachability. Read by Step state-transition methods (SetQuestLive / SetQuestResolved /
	 * SetQuestDeactivated) to walk up and re-derive each ancestor container's Live state.
	 */
	UPROPERTY(VisibleDefaultsOnly, BlueprintReadOnly)
	TArray<FGameplayTag> AncestorContainerTags;

public:
	/**
	 * The runtime half of the activation context handed to the objective - the caller's IncomingParams plus the
	 * framework-stamped Provenance and IncomingOutcomeTag. Set in ActivateInternal before OnNodeStarted fires, so
	 * HandleOnNodeStarted's RecordEntry captures a populated snapshot for the registry's start record. Also drives
	 * chain propagation: ChainToNextNodes reads IncomingParams.OriginChain to extend the forwarded chain for
	 * downstream steps. Cleared in DeactivateInternal.
	 */
	UPROPERTY(Transient)
	FQuestObjectiveRuntimeContext ReceivedRuntimeContext;

	/**
	 * Populated from the objective's forward-params at completion. Read by ChainToNextNodes to pre-stamp
	 * downstream PendingActivationContext before activation. Transient across step activations.
	 */
	UPROPERTY(Transient)
	FQuestObjectiveActivationParams CompletionForwardParams;
	
private:
	UPROPERTY()
	TObjectPtr<UQuestObjective> LiveObjective;

	/** Completion payload captured from the objective before teardown. Read by the manager during context assembly. */
	FQuestObjectiveTriggerContext CompletionContext;

	UFUNCTION()
	void OnObjectiveComplete(FGameplayTag OutcomeTag, FName PathIdentity);

	UFUNCTION()
	void OnObjectiveProgress(FQuestObjectiveTriggerContext ProgressContext);
	
	UFUNCTION()
	void OnObjectiveRefused(FGameplayTag RefusalReason, FQuestObjectiveTriggerContext TriggerContext);

	UFUNCTION()
	void OnObjectiveTriggerDeactivation(FGameplayTag OutcomeTag, FQuestObjectiveTriggerContext FinalContext);

	UFUNCTION()
	void OnObjectiveTriggerSatisfied(FQuestObjectiveTriggerContext Context);

	/** Packs this Step's authored UPROPERTYs into the objective's authored-config half. Identical for fresh activation and save restore. */
	FQuestObjectiveAuthoredConfig BuildAuthoredConfig() const;

	/**
	 * Instantiates the live objective owned by this step and dispatches
	 * OnObjectiveActivated. The instantiation half of activation with no lifecycle side effects - shared by the normal
	 * ActivateInternal path and the save-restore RestoreObjective path.
	 */
	void InstantiateLiveObjective(const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime, FGameplayTag InContextualTag);

	/**
	 * Drops the live association and marks the objective released. The single place the
	 * Step lets go of an objective: at the end of the frame a completion happened in, immediately on interruption, and
	 * defensively if a new activation arrives while an old objective is still held.
	 */
	void ReleaseLiveObjective();
	void InterruptLiveObjective();

	/**
	 * Queues ReleaseLiveObjective for the next tick, so the completing frame's execution chain - the Blueprint work
	 * placed after a Complete Objective node, and the manager's whole resolution cascade - runs with this Step still
	 * listening. Releases immediately when there is no world to schedule against.
	 */
	void ScheduleCompletedObjectiveRelease();
	
public:
	FORCEINLINE TSoftClassPtr<UQuestObjective> GetQuestObjective() const { return QuestObjective; }
	FORCEINLINE const TSet<TSoftObjectPtr<AActor>>& GetTargetActors() const { return TargetActors; }
	FORCEINLINE const TSet<TSoftClassPtr<AActor>>& GetTargetClasses() const { return TargetClasses; }
	FORCEINLINE int32 GetNumberOfElements() const { return NumberOfElements; }
	FORCEINLINE TSoftObjectPtr<UQuestObjectiveConfig> GetConfigAsset() const { return ConfigAsset; }
	FORCEINLINE UQuestObjective* GetLiveObjective() const { return LiveObjective; }
	FORCEINLINE EPrerequisiteGateMode GetPrerequisiteGateMode() const { return PrerequisiteGateMode; }
	FORCEINLINE const FQuestObjectiveTriggerContext& GetCompletionContext() const { return CompletionContext; }
	FORCEINLINE const FQuestObjectiveRuntimeContext& GetReceivedRuntimeContext() const { return ReceivedRuntimeContext; }
	FORCEINLINE const FQuestObjectiveActivationParams& GetCompletionForwardParams() const { return CompletionForwardParams; }
	FORCEINLINE const TArray<FGameplayTag>& GetAncestorContainerTags() const { return AncestorContainerTags; }
};

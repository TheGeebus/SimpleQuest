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
 * The runtime node for a Step: one objective, and the targets and settings it is given. The compiler makes one for each Step in a
 * questline. It is not a class to derive from - a Step's behavior comes from its objective.
 */
UCLASS()
class SIMPLEQUEST_API UQuestStep : public UQuestNodeBase
{
	GENERATED_BODY()

	friend class FQuestlineGraphCompiler; 

	/** Test-only: the step-gate tests set the objective class, gate mode, and prerequisites a compile would. */
	friend class FQuestStepGateTestAccess;

public:
	virtual void Activate(const FQuestNodeCall& Call, FGameplayTag InContextualTag, bool bBypassPrerequisites) const override;

	virtual bool IsStepNode() const override { return true; }
	
	/**
	 * Save-restore replay. Rebuilds the live objective from a saved activation snapshot WITHOUT firing the lifecycle
	 * (no start report, so no SetQuestLive / lifecycle events / entry record - those fired at the original start and
	 * were restored in bulk). Stamps EQuestActivationProvenance::Restored on the runtime context so the objective can
	 * distinguish a load from a fresh start. Called by UQuestManagerSubsystem::RestoreQuestlineGraph for each Step the
	 * restored WorldState marks Live. IncomingParams is the caller's saved runtime input (FQuestEntryArrival::
	 * ActivationParamsSnapshot); the Step's authored config re-derives here from its own UPROPERTYs.
	 */
	void RestoreObjective(const FQuestNodeCall& Call, const FQuestObjectiveActivationParams& IncomingParams, FGameplayTag InContextualTag) const;

	/**
	 * Stops a running objective before it has finished: tells it Interrupted, then lets go of it. Does nothing when there is none,
	 * or when it has already completed. The Step itself stays as it is; whoever calls this decides what happens to it.
	 */
	void InterruptObjective(const FQuestNodeCall& Call) const;

	/** Creates this Step's objective and activates it. The last thing a start does. */
	void StartObjective(const FQuestNodeCall& Call, const FQuestObjectiveRuntimeContext& Runtime, FGameplayTag InContextualTag) const;

	/** Completes this Step as if its objective had just finished this way, for a save that was made while that was happening. */
	void FinishAs(const FQuestNodeCall& Call, const FQuestObjectiveRuntimeContext& Received, const FQuestObjectiveTriggerContext& Context, const FQuestObjectiveActivationParams& ForwardParams, FGameplayTag OutcomeTag, FName PathIdentity) const;

	/**
	 * This Step's objective has just completed, in the call's game. Runs the objective's cleanup, keeps what it completed with, and
	 * tells the manager the Step is done. The quest manager calls this when the objective it listens to reports its completion.
	 */
	void OnObjectiveComplete(const FQuestNodeCall& Call, FGameplayTag OutcomeTag, FName PathIdentity) const;

protected:
	virtual void ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const override;
	virtual void DeactivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const override;
	virtual void EndRun(const FQuestNodeCall& Call) const override;
	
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
	 * ComputeContainerReachability. Read by Step state-transition methods (SetQuestLive / WriteCompleted /
	 * MarkQuestDeactivated) to walk up and re-derive each ancestor container's Live state.
	 */
	UPROPERTY(VisibleDefaultsOnly, BlueprintReadOnly)
	TArray<FGameplayTag> AncestorContainerTags;

private:
	static void UnregisterObjectiveFromQuestStateSubsystem(UQuestObjective* Objective, const UWorld* World);
	
	/** Packs this Step's authored UPROPERTYs into the objective's authored-config half. Identical for fresh activation and save restore. */
	FQuestObjectiveAuthoredConfig BuildAuthoredConfig() const;

	/**
	 * Creates the objective for this Step in the call's game, keeps it on that game's record of the Step, has the game's quest manager
	 * listen to it, registers it with the state subsystem, and dispatches OnObjectiveActivated. The instantiation half of activation
	 * with no lifecycle side effects - shared by the normal ActivateInternal path and the save-restore RestoreObjective path. A Step
	 * that no game's quest manager runs has no record, and gets no objective.
	 */
	void InstantiateLiveObjective(const FQuestNodeCall& Call, const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime, FGameplayTag InContextualTag) const;

	/**
	 * Has the call's quest manager stop listening to the objective its record of this Step holds, marks the objective released, and
	 * clears it from the record. The single place a game lets go of a Step's objective: at the end of the frame a completion happened
	 * in, immediately on interruption, and defensively if a new activation arrives while an old objective is still held.
	 */
	void ReleaseLiveObjective(const FQuestNodeCall& Call) const;

	/**
	 * Queues ReleaseLiveObjective for the next tick, so the completing frame's execution chain - the Blueprint work
	 * placed after a Complete Objective node, and the manager's whole resolution cascade - runs with this Step still
	 * listening. Releases immediately when there is no world to schedule against.
	 */
	void ScheduleCompletedObjectiveRelease(const FQuestNodeCall& Call) const;
	
public:
	FORCEINLINE TSoftClassPtr<UQuestObjective> GetQuestObjective() const { return QuestObjective; }
	FORCEINLINE const TSet<TSoftObjectPtr<AActor>>& GetTargetActors() const { return TargetActors; }
	FORCEINLINE const TSet<TSoftClassPtr<AActor>>& GetTargetClasses() const { return TargetClasses; }
	FORCEINLINE int32 GetNumberOfElements() const { return NumberOfElements; }
	FORCEINLINE TSoftObjectPtr<UQuestObjectiveConfig> GetConfigAsset() const { return ConfigAsset; }
	FORCEINLINE EPrerequisiteGateMode GetPrerequisiteGateMode() const { return PrerequisiteGateMode; }
	FORCEINLINE const TArray<FGameplayTag>& GetAncestorContainerTags() const { return AncestorContainerTags; }
};

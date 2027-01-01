// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Quests/Types/QuestObjectiveActivationParams.h"
#include "Quests/Types/QuestObjectiveDeactivationReason.h"
#include "Quests/Types/QuestObjectiveRuntimeContext.h"
#include "Quests/Types/QuestObjectiveTriggerContext.h"
#include "Quests/Types/QuestRoleSourceInfo.h"
#include "Quests/Types/QuestStepEnums.h"
#include "Quests/Types/SimpleQuestObjectiveSaveState.h"
#include "QuestObjective.generated.h"


/**
 * Base class with functions intended to be overridden to provide logic for the completion of a given quest step.
 *
 * Outcome tags are discovered automatically by the editor from two primary sources on subclasses:
 * K2 node scan (Blueprint) and UPROPERTY reflection (C++). A virtual fallback (GetPossibleOutcomes)
 * is available for programmatic or dynamic cases. See GetPossibleOutcomes for full documentation.
 */
UCLASS(Blueprintable)
class SIMPLEQUEST_API UQuestObjective : public UObject
{
	GENERATED_BODY()

public:
	DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnEnableTarget, UObject*, InTargetObject, bool, bNewIsEnabled);
	FOnEnableTarget OnEnableTarget;

	/**
	 * The next five tell the framework what this objective did. The quest manager of the game that started the Step listens to them
	 * (UQuestManagerSubsystem::ListenToObjective), so each report is handled in that game. They are C++ delegates: bind with AddUObject
	 * or AddWeakLambda.
	 */
	DECLARE_MULTICAST_DELEGATE_TwoParams(FQuestObjectiveComplete, FGameplayTag /*OutcomeTag*/, FName /*PathIdentity*/);
	FQuestObjectiveComplete OnQuestObjectiveComplete;

	DECLARE_MULTICAST_DELEGATE_OneParam(FOnQuestObjectiveProgress, const FQuestObjectiveTriggerContext& /*ProgressContext*/);
	FOnQuestObjectiveProgress OnQuestObjectiveProgress;

	DECLARE_MULTICAST_DELEGATE_TwoParams(FOnQuestObjectiveRefused, FGameplayTag /*RefusalReason*/,
		const FQuestObjectiveTriggerContext& /*TriggerContext*/);

	/**
	 * Fired by RefuseTrigger when the objective sees a SendTriggerEvent fire but declines to act on it. The quest manager
	 * publishes FQuestTriggerResponseEvent(Refused) on the step's tag channel so adopters bound to
	 * UQuestTriggerComponent::OnQuestTriggerResponded receive the refusal with the originating TriggerContext echoed back
	 * for own-fire filtering.
	 */
	FOnQuestObjectiveRefused OnQuestObjectiveRefused;

	DECLARE_MULTICAST_DELEGATE_TwoParams(FOnQuestObjectiveTriggerDeactivation, FGameplayTag /*OutcomeTag*/,
		const FQuestObjectiveTriggerContext& /*FinalContext*/);

	/**
	 * Fired by PublishTriggerDeactivation when the objective explicitly signals "I'm done consuming fires on this trigger"
	 * without ending the step. The quest manager publishes FQuestTriggerDeactivatedEvent with EndReason = Manual. Distinct
	 * from the auto-publish path (Completed / Interrupted) that fires alongside the step's lifecycle transitions.
	 */
	FOnQuestObjectiveTriggerDeactivation OnQuestObjectiveTriggerDeactivation;

	DECLARE_MULTICAST_DELEGATE_OneParam(FOnQuestObjectiveTriggerSatisfied, const FQuestObjectiveTriggerContext& /*Context*/);

	/**
	 * Fired by PublishTriggerSatisfied when the Objective marks a specific Trigger Component's actor as having
	 * been consumed by a multi-target satisfaction list. The quest manager publishes FQuestTriggerSatisfiedEvent on the
	 * step's tag channel. Trigger Components subscribe to that event and filter by own-actor to react per-target.
	 */
	FOnQuestObjectiveTriggerSatisfied OnQuestObjectiveTriggerSatisfied;

	DECLARE_DELEGATE_RetVal_TwoParams(bool, FQuestObjectiveProgressGate, EQuestProgressRequest, const FQuestObjectiveTriggerContext&);

	/**
	 * Bound by the quest manager of the game that started the Step, which answers for that game. The delegates above tell the
	 * framework what happened; this one asks first, and returns the answer. Subclasses ask through PassesProgressGate.
	 */
	FQuestObjectiveProgressGate ProgressGate;

	/**
	 * Outcome Tag Discovery																						<br>
	 * ---------------------																						<br>
	 * The editor discovers outcome tags from two primary sources. All results merge
	 * into a single deduplicated set - pins on the Step node reflect the union.
	 *
	 * 1. K2 Node Scan (Blueprint subclasses):																		
	 *    - Place UK2Node_CompleteObjectiveWithOutcome nodes in event graphs.							
	 *    - Each node's OutcomeTag is discovered automatically.
	 *
	 * 2. UPROPERTY Reflection (C++ subclasses):																	
	 *    - Declare FGameplayTag properties with the ObjectiveOutcome metadata specifier.				
	 *    - Back each tag with UE_DEFINE_GAMEPLAY_TAG to guarantee registration before CDO
	 *      construction. Bare RequestGameplayTag in a constructor will fail if the tag
	 *      is not yet loaded from INI at module init time.
	 *    - The editor discovers tagged properties via TFieldIterator reflection scan.
	 *																									
	 *        - In the header:																						<br>
	 *			   UPROPERTY(EditDefaultsOnly, meta = (Categories = "SimpleQuest.Outcome", ObjectiveOutcome))	<br>
	 *			   FGameplayTag Outcome_Reached;	
	 *																									
	 *        - In the .cpp (file scope):																			<br>
	 *			   UE_DEFINE_GAMEPLAY_TAG(Tag_Outcome_Reached, "SimpleQuest.Outcome.Reached")
	 *
	 *        - In the constructor:																					<br>
	 *			   Outcome_Reached = Tag_Outcome_Reached;
	 *
	 *        - In TryCompleteObjective:																			<br>
	 *			   CompleteObjectiveWithOutcome(Outcome_Reached);											
	 *																									
	 *    - Categories="Quest.Outcome" filters the tag picker to the outcome namespace.					
	 *    - ObjectiveOutcome marks the property for discovery - no value needed,
	 *      presence is sufficient.
	 *
	 * Both sources are additive across the inheritance chain. A Blueprint subclass of a
	 * C++ class that declares ObjectiveOutcome properties will produce pins for both sets combined.
	 * Use 'Add Call to Parent Function' context menu option by right-clicking the event node to add a
	 * call to any C++ implementation on the appropriate branch in the child Objective blueprint.
	 *
	 * Override this virtual as a fallback for programmatic or dynamic outcomes that cannot be
	 * expressed as individual UPROPERTY members or K2 nodes - e.g. configuration-driven outcomes
	 * computed at CDO construction time. Tags returned here are not constrained to the
	 * SimpleQuest.Outcome namespace. Base implementation returns an empty array.
	 *
	 * @see FSimpleQuestEditorUtilities::DiscoverObjectivePaths
	 * @see UK2Node_CompleteObjectiveWithOutcome
	 */
	virtual TArray<FGameplayTag> GetPossibleOutcomes() const;

	// ── §4.33 Phase 1 - runtime self-introspection ─────────────────────────────────────────────────────────
	//
	// Lets an Objective discover its own identity in the framework's address space and find authored actors
	// targeting its Step. OwningStepTag is cached at activation dispatch (lifetime-stable - the Objective
	// doesn't migrate between Steps). Alias-tag and trigger / giver lookups chain through the QuestState-
	// Subsystem's existing query surface; no per-instance caching for the rare-cheap cases.

	/**
	 * The ContextualTag of the Step that hosts this Objective. Valid from OnObjectiveActivated onward; empty
	 * after OnObjectiveDeactivated.
	 */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Quest|Objectives")
	FGameplayTag GetOwningStepTag() const { return OwningStepTag; }

	/**
	 * Why this objective is being deactivated. Meaningful ONLY during OnObjectiveDeactivated - Unspecified at every
	 * other time, including before the first activation and after the step releases the objective.
	 */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Quest|Objectives")
	EQuestObjectiveDeactivationReason GetDeactivationReason() const { return DeactivationReason; }

	/**
	 * Returns the AssetScopedAliasTags for this Objective's owning Step - every additional perspective tag
	 * that LinkedQuestline ancestors have registered for the Step. Empty for top-level content (typical case).
	 * Uncached - lookup-per-call via QSS's existing alias index.
	 */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Quest|Objectives")
	TArray<FGameplayTag> GetOwningStepAliasTags() const;

	/**
	 * Convenience: every Trigger source currently registered against this Objective's owning Step (canonical
	 * + aliases). Pure composition over QuestStateSubsystem::GetActiveTriggersForTag - closes the "where are
	 * the actors targeting me?" loop without adopters maintaining a parallel tag → actor registry.
	 */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Quest|Objectives")
	TArray<FQuestRoleSourceInfo> GetTriggersTargetingThisStep() const;

	/** Convenience: every Giver source currently registered against this Objective's owning Step. */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Quest|Objectives")
	TArray<FQuestRoleSourceInfo> GetGiversTargetingThisStep() const;

	/**
	 * Step-facing entry point for initializing objective target parameters. Thin C++ forwarder to the protected
	 * BlueprintNativeEvent SetObjectiveTarget - routes through the engine's UFunction thunk so BP overrides in
	 * subclass objectives fire correctly. Not UFUNCTION; intentionally invisible to BP.
	 */
	void DispatchOnObjectiveActivated(const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime, FGameplayTag InOwningStepTag);

	/**
	 * Manager-facing entry point for triggering objective evaluation. Thin C++ forwarder to the protected
	 * BlueprintNativeEvent TryCompleteObjective. Same thunk-routing behavior as DispatchSetObjectiveTarget.
	 */
	void DispatchTryCompleteObjective(const FQuestObjectiveTriggerContext& InContext);

	/**
	 * Step-facing entry point for tearing down the objective. Thin C++ forwarder to the protected
	 * BlueprintNativeEvent OnObjectiveDeactivated. Same thunk-routing behavior as DispatchOnObjectiveActivated.
	 *
	 * Called by UQuestStep BOTH on the interruption path (InterruptObjective: the step was deactivated, its run
	 * ended, or Resolve Quest completed it) AND on the completion path (OnObjectiveComplete), before the step releases
	 * its reference to the objective. Gives subclasses a symmetric hook to OnObjectiveActivated for unsubscribing from
	 * external event sources, releasing UI handles, stopping timers, etc.
	 *
	 * Does NOT fire when the game ends (PIE end): the objective goes with its game's quest manager, and nothing calls it first.
	 * Subclasses subscribing to non-UE systems should defend against that via TWeakObjectPtr or
	 * equivalent standard UE patterns.
	 * 	 
	 * Reason is stored on the objective for the duration of the call and readable via GetDeactivationReason(), so an
	 * override can branch on completion-versus-interruption without a signature change. Deliberately has no default:
	 * a custom Step calling this should say which path it is on rather than inherit a guess.
	 */
	void DispatchOnObjectiveDeactivated(EQuestObjectiveDeactivationReason Reason);
	
	/**
	 * Step-facing entry point marking this Objective as released: its owning Step has unbound from it and dropped its
	 * reference. Called from UQuestStep::ReleaseLiveObjective at the end of the frame the Objective completed in, or
	 * immediately if the Step was interrupted. Every publish entry point checks the flag and warns, so work landing
	 * past the boundary is audible instead of quietly reaching nobody. Not UFUNCTION; intentionally invisible to BP.
	 */
	void MarkReleased() { bIsReleased = true; }

	/**
	 * The world of the game this objective runs in. An objective is created for one start of one Step in one game, so it can remember
	 * which, where the Step it belongs to is shared by every game and cannot. A Blueprint objective's nodes that need a world, and
	 * GetWorld in C++, reach that game through this.
	 */
	virtual UWorld* GetWorld() const override;

	/** Step-facing: the Step that creates this objective tells it which game it was created in. Not UFUNCTION. */
	void SetOwningGame(UGameInstance* InGame) { OwningGame = InGame; }
	
	// ── Save/load - per-instance state hook ───────────────────────────────────────────────────────────────
	//
	// Objectives that carry durable per-instance progress (e.g. a running count) override these so save/load can
	// persist and re-apply it. Base returns empty / no-op - a stateless objective needs nothing. Capture runs at save;
	// Restore runs AFTER the objective is rebuilt on load (which has already reset it), so the override re-applies the
	// saved values. BlueprintNativeEvent: C++ override appends _Implementation.

	/** Capture this objective's durable progress into a save-state struct. Base returns empty (nothing to persist). */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "Quest|Objectives")
	FSimpleQuestObjectiveSaveState CaptureObjectiveState() const;

	/** Re-apply progress from a save-state struct after the objective has been rebuilt on load. Base is a no-op. */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "Quest|Objectives")
	void RestoreObjectiveState(const FSimpleQuestObjectiveSaveState& State);
	
protected:
	/**
	 * Set the initial conditions for the quest step. This event may be overridden to provide a convenient place
	 * to bind additional delegates. (see: UGoToQuestObjective)
	 *
	 * BlueprintProtected: not callable from BP outside the UQuestObjective class hierarchy. Call via the public
	 * DispatchSetObjectiveTarget from C++; subclass BPs override normally (the Override dropdown still lists it).
	 *
 	 * Delivered as two parts: Authored (this Step's design-time config) and Runtime (the caller's incoming context plus
	 * framework-stamped provenance/outcome). The framework does NOT merge them - the objective composes whatever it needs,
	 * with full provenance over which values are authored vs caller-supplied.
	 *
	 * @param Authored design-time config packed from the Step's UPROPERTYs (target classes/actors, element count, config asset)
	 * @param Runtime  the caller's IncomingParams (instigator, custom data, lineage, target overrides) + Provenance + IncomingOutcomeTag
	 */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, meta = (BlueprintProtected = "true"), Category = "Quest|Objectives")
	void OnObjectiveActivated(const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime);

	/**
	 * Symmetric partner to OnObjectiveActivated. Fires whenever the owning step is releasing the objective: when the objective
	 * completes, AND when it is interrupted because the step was deactivated, its run ended, or Resolve Quest completed the step.
	 * Override to unsubscribe from external event sources, tear down UI handles, release timers, etc.
	 *
	 * The objective is still live when this fires, and STAYS live for the rest of the frame, so work placed after a
	 * Complete Objective node still reaches its listeners. The Step releases it at the end of the completing frame,
	 * or immediately if the step was interrupted. Inside the override you can call EnableQuestTargetActors(false),
	 * inspect TargetActors, read state stored during OnObjectiveActivated.
	 *
	 * BlueprintProtected: not callable from BP outside the UQuestObjective class hierarchy. Call via the
	 * public DispatchOnObjectiveDeactivated from C++; subclass BPs override normally.
	 */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, meta = (BlueprintProtected = "true"), Category = "Quest|Objectives")
	void OnObjectiveDeactivated();

	/**
	 * Count one unit of input and determine if the step should end in success or failure. This event is intended to be
	 * overridden by child classes to provide the logic for quest step completion. It runs for each Trigger component fire the
	 * Step lets through, and for each unit the objective sends through RequestProgress, so one override counts both.
	 *
	 * This function should be used to count elements or perform additional logic and call CompleteObjectiveWithOutcome
	 * (via the K2 Complete Objective node in BP) to signal completion. Base class has no default implementation; override
	 * in C++ or Blueprint subclasses.
	 *
	 * BlueprintProtected - not callable from BP outside the UQuestObjective class hierarchy. Call via the public
	 * DispatchTryCompleteObjective from C++; subclass BPs override normally.
	 *
	 * Example child objectives: UGoToQuestObjective and UKillClassQuestObjective
	 * @param InContext the context of this trigger event containing the triggered actor, any relevant instigator, and an
	 *					optional designer-defined instanced struct that may contain additional fields as needed.
	 */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, meta = (BlueprintProtected = "true"), Category = "Quest|Objectives")
	void TryCompleteObjective(const FQuestObjectiveTriggerContext& InContext);

	/**
	 * Call this for each unit of input the objective takes from somewhere other than a Trigger component: a signal, a fact, a
	 * timer. The Step answers by the same rules as a Trigger component's fire. While it's Blocked, or on Gate Progression with
	 * its prerequisites unmet, the unit is refused: nothing is counted, and Progress Refused says why. Otherwise
	 * TryCompleteObjective runs with this context, and counts it. A refused unit isn't saved for later; the next call asks again.
	 *
	 * Request before counting, report after. Do the counting in TryCompleteObjective and call ReportProgress from there. Don't
	 * call RequestProgress from inside TryCompleteObjective: that's the function it runs.
	 *
	 * @param InContext	what happened, as for a trigger fire. OriginatingTriggerComponent is cleared, since no component sent this.
	 * @return true if the unit went through to TryCompleteObjective. False if it was refused, or the objective is already done.
	 */
	UFUNCTION(BlueprintCallable, meta = (BlueprintProtected = "true", AutoCreateRefTerm = "InContext"), Category = "Quest|Objectives")
	bool RequestProgress(const FQuestObjectiveTriggerContext& InContext);

	
	/**
	 * Completes the objective with a runtime outcome tag and optional explicit path identity. PathIdentity routes
	 * the completion through the Step's structurally-keyed pin map (NextNodesByPath); when NAME_None, the manager
	 * auto-derives PathIdentity from OutcomeTag.GetTagName() so static K2 placements behave identically to pre-
	 * Bundle-Y. Dynamic K2 placements supply an explicit PathIdentity authored on the K2 node's PathName field.
	 *
	 * Direct C++ callers can also supply PathIdentity explicitly; legacy callers passing only OutcomeTag get the
	 * auto-derive fallback via the default argument.
	 *
	 * While the Step is Blocked the completion is refused: Progress Refused goes out, and the objective keeps running, so
	 * completing again after the block clears works. HasCompleted says whether a completion was accepted. While prerequisites are
	 * unmet it is accepted, and the Step completes once they're met.
	 */
	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", AutoCreateRefTerm = "InCompletionContext,InForwardParams"), Category = "Quest|Objectives")
	void CompleteObjectiveWithOutcome(FGameplayTag OutcomeTag, FName PathIdentity = NAME_None, const FQuestObjectiveTriggerContext& InCompletionContext = FQuestObjectiveTriggerContext(), const FQuestObjectiveActivationParams& InForwardParams = FQuestObjectiveActivationParams());
	
	/**
	 * Broadcasts an objective-progress signal to the framework via OnQuestObjectiveProgress. Progress events
	 * are PURELY EXPLICIT - the framework never auto-fires Progress as part of completion or any other
	 * implicit lifecycle path. Objectives that want a "final X/X tick" before completing call ReportProgress
	 * with the final state, then CompleteObjectiveWithOutcome.
	 *
	 * Some objectives have no per-fire progress semantic at all (e.g., a binary "interacted yes/no" objective)
	 * and never call this method. Listeners receive zero Progress events for those objectives, exactly as
	 * intended - no event-shape filtering required at the listener side.
	 *
	 * While the Step is Blocked the report is refused: Progress Refused goes out in its place. It can't undo what the objective
	 * already counted, so ask with RequestProgress before counting.
	 */
	UFUNCTION(BlueprintCallable, Category = "Quest|Objectives")
	void ReportProgress(const FQuestObjectiveTriggerContext& ProgressContext);

	/**
	 * Asks the owning Step whether this may go through. When it may not, the Step has already published Progress Refused by the
	 * time this returns false. For C++ subclasses that keep a count of their own, as UCountingQuestObjective does: ask before
	 * changing it. RequestProgress, ReportProgress, and CompleteObjectiveWithOutcome ask for themselves. An objective that no
	 * Step is running always passes.
	 */
	bool PassesProgressGate(EQuestProgressRequest Request, const FQuestObjectiveTriggerContext& Context) const;
	
	/**
	 * Declines a trigger fire that reached this objective. Step forwards to manager, which publishes
	 * FQuestTriggerResponseEvent(Refused) on the step's tag channel. Use from within TryCompleteObjective when an
	 * incoming fire doesn't satisfy game-logic conditions (wrong actor, missing item, wrong phase) and should be
	 * surfaced to the trigger actor's UI rather than silently dropped.
	 *
	 * RefusalReason is designer-defined and consumed by the trigger actor's response handler - typically a
	 * SimpleQuest.Refusal.* descendant or any tag whose subscribers know how to translate to UI / audio.
	 *
	 * Echoes the originating TriggerContext through to the published event so UQuestTriggerComponent's filter
	 * (TriggeredActor == GetOwner()) resolves correctly. Adopters should typically pass the InContext their
	 * TryCompleteObjective override received, not construct a fresh empty one.
	 */
	UFUNCTION(BlueprintCallable, meta = (BlueprintProtected = "true", AutoCreateRefTerm = "TriggerContext"), Category = "Quest|Objectives")
	void RefuseTrigger(FGameplayTag RefusalReason, const FQuestObjectiveTriggerContext& TriggerContext);

	/**
	 * Manually signals "the trigger side of this step's lifecycle is wrapping" without affecting the step's own
	 * lifecycle. Step forwards to manager, which publishes FQuestTriggerDeactivatedEvent with EndReason = Manual.
	 * Distinct from the auto-publish path fired by the manager adjacent to FQuestEndedEvent / FQuestDeactivatedEvent
	 * (EndReason = Completed / Interrupted) - Manual fires don't change the step's state, only notify trigger-side
	 * subscribers.
	 *
	 * Use when an objective wants to release trigger-side audiences early - e.g., a multiphase objective that's
	 * done with one trigger volume's input but isn't yet ready to complete the step.
	 */
	UFUNCTION(BlueprintCallable, meta = (BlueprintProtected = "true", AutoCreateRefTerm = "FinalContext"), Category = "Quest|Objectives")
	void PublishTriggerDeactivation(FGameplayTag OutcomeTag, const FQuestObjectiveTriggerContext& FinalContext);

	/**
	 * Signals that a specific Trigger Component's actor has been consumed by a multi-target satisfaction list. Step
	 * forwards to manager, which publishes FQuestTriggerSatisfiedEvent on the step's tag channel with the satisfied
	 * actor's reference. Trigger Components watching the step filter by SatisfiedActor == GetOwner() and broadcast
	 * their OnQuestTriggerSatisfied delegate.
	 *
	 * Distinct from PublishTriggerDeactivation: that signals the trigger SIDE wrapping for all watching components;
	 * this signals one specific actor's contribution is consumed while the step continues for other targets. Pair
	 * with a final CompleteObjectiveWithOutcome call once every target has been satisfied.
	 *
	 * Use from a multi-target Objective subclass: in TryCompleteObjective_Implementation, identify the firing actor,
	 * check it against the still-pending target set, and if matched call this with the context. Echoes the trigger
	 * context through to the published event so own-fire filtering symmetry holds.
	 */
	UFUNCTION(BlueprintCallable, meta = (BlueprintProtected = "true", AutoCreateRefTerm = "TriggerContext"), Category = "Quest|Objectives")
	void PublishTriggerSatisfied(const FQuestObjectiveTriggerContext& TriggerContext);
	
	UFUNCTION(BlueprintCallable, Category = "Quest|Objectives")
	void EnableTargetObject(UObject* Target, bool bIsTargetEnabled) const;

	UFUNCTION(BlueprintCallable, Category = "Quest|Objectives")
	void EnableQuestTargetActors(bool bIsTargetEnabled);

	UFUNCTION(BlueprintCallable, Category = "Quest|Objectives")
	void EnableQuestTargetClasses(bool bIsTargetEnabled) const;
	
private:
	/** Set by CompleteObjectiveWithOutcome. Read by the step via TakeCompletionContext. */
	UPROPERTY()
	FQuestObjectiveTriggerContext CompletionContext;
	
	/**
	 * Cached InContext from the most-recent DispatchTryCompleteObjective call. Used by ResolveTriggerContext to
	 * auto-forward TriggeredActor / Instigator / CustomData when adopters call ReportProgress / Complete /
	 * RefuseTrigger / PublishTriggerDeactivation without passing context - AND to force the framework-stamped
	 * OriginatingTriggerComponent through immune to adopter mutation, guaranteeing the publishing trigger
	 * component receives its own feedback.
	 */
	UPROPERTY()
	FQuestObjectiveTriggerContext LastTriggerContext;

	/**
	 * Field-level overlay: returns AdopterContext with TriggeredActor / Instigator / CustomData fallback-populated
	 * from LastTriggerContext where the adopter left them unset, AND OriginatingTriggerComponent force-overridden
	 * from LastTriggerContext unconditionally. Adopters who pass explicit attribution win on the first three fields;
	 * the originating-component identity stays framework-owned so own-fire filtering can't be broken by adopter
	 * re-targeting of TriggeredActor for game-logic reasons.
	 */
	FQuestObjectiveTriggerContext ResolveTriggerContext(const FQuestObjectiveTriggerContext& AdopterContext) const;
	
	/**
	 * Optional designer-supplied params to forward to downstream step activations on completion. Read by the step
	 * via TakeForwardActivationParams. Empty (default) is the common case - in which only the chain propagation
	 * fields get forwarded on handoff.
	 */
	UPROPERTY()
	FQuestObjectiveActivationParams ForwardActivationParams;

	/**
	 * Cached identity of the Step that hosts this Objective. Set by UQuestStep::ActivateInternal via
	 * DispatchOnObjectiveActivated before the BP event fires; cleared in DispatchOnObjectiveDeactivated.
	 * Owning Step doesn't migrate during the Objective's lifetime - single cache, trivial property getter.
	 */
	UPROPERTY(VisibleAnywhere)
	FGameplayTag OwningStepTag;

	/**
	 * Set the moment CompleteObjectiveWithOutcome begins, before its broadcast, so a re-entrant call from inside
	 * that broadcast is caught as well. Gates COMPLETION ONLY - every other publish entry point keeps working
	 * afterward, which is what makes post-completion work a supported authoring pattern rather than a trap.
	 */
	UPROPERTY()
	bool bHasCompleted = false;
	
	/**
	 * Set by the owning Step when it releases this Objective. Distinct from bHasCompleted: an interrupted Objective is
	 * released without ever completing, and a completed one stays unreleased for the remainder of its frame.
	 */
	UPROPERTY()
	bool bIsReleased = false;

	/** The game this objective was created in. See GetWorld. */
	TWeakObjectPtr<UGameInstance> OwningGame;

	/**
	 * Logs a Warning naming EntryPoint when this Objective has already been released, and reports whether it had. The
	 * pure publishes warn and carry on - a delegate an adopter bound directly is still theirs to receive - while
	 * CompleteObjectiveWithOutcome refuses, because it is the one that mutates state.
	 */
	bool WarnIfReleased(const TCHAR* EntryPoint) const;

	/**
	 * Set by DispatchOnObjectiveDeactivated before the BP event fires and cleared immediately after, so the getter is
	 * honest outside the call. Same idiom as OwningStepTag, for the same reason: capability without a signature break.
	 */
	UPROPERTY(VisibleAnywhere)
	EQuestObjectiveDeactivationReason DeactivationReason = EQuestObjectiveDeactivationReason::Unspecified;
	
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, meta = (AllowPrivateAccess = true), Category = Targets)
	TSet<TSoftObjectPtr<AActor>> TargetActors;
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, meta = (AllowPrivateAccess = true), Category = Targets)
	TSet<TSoftClassPtr<AActor>> TargetClasses;
	
public:
	FORCEINLINE const TSet<TSoftObjectPtr<AActor>>& GetTargetActors() const { return TargetActors; }
	FORCEINLINE const TSet<TSoftClassPtr<AActor>>& GetTargetClasses() const { return TargetClasses; }
	FQuestObjectiveTriggerContext TakeCompletionContext() { return MoveTemp(CompletionContext); }
	const FQuestObjectiveTriggerContext& GetCompletionContext() const { return CompletionContext; }
	FQuestObjectiveActivationParams TakeForwardActivationParams() { return MoveTemp(ForwardActivationParams); }
	const FQuestObjectiveActivationParams& GetForwardActivationParams() const { return ForwardActivationParams; }
	
	/**
	 * True once this objective has resolved. The Step reads it to avoid re-firing deactivation hooks, and the
	 * save path reads it to skip capturing state for objectives that are done.
	 */
	UFUNCTION(BlueprintPure, Category = "Quest|Objectives")
	FORCEINLINE bool HasCompleted() const { return bHasCompleted; }
	
	/**
	 * True once the owning Step has unbound from this Objective. Nothing published after this point reaches the
	 * framework - the Objective says so rather than failing silently.
	 */
	UFUNCTION(BlueprintPure, Category = "Quest|Objectives")
	FORCEINLINE bool IsReleased() const { return bIsReleased; }
};

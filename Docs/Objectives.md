# Objectives

*Part of the [SimpleQuest documentation](../README.md#documentation).*

Objectives are the primary variation point of the framework - they occupy the same place in SimpleQuest that Abilities occupy in GAS: the type you subclass, where your own gameplay lives, and the thing to understand before the rest of the framework means much. The surface is much smaller, though - three `BlueprintNativeEvent` overrides, covered below. Most games will author at least one custom Objective subclass, and the reference implementations shipped in the plugin cover common patterns without being a complete library.

## What an Objective is

An Objective is a stateful observer that subscribes to gameplay events, decides when it's complete, and emits a named outcome tag. Each Step in a Questline hosts exactly one Objective at runtime. The Objective owns the state that determines completion and the outcome that routes what happens next.

See also [Diagram: Lifecycle of a Step](StepLifecycleDiagram.md) to see where an Objective fits into the flow of the Step node that hosts it during its LIVE state.

## Reference implementations

Base classes intended to be subclassed:

- **`UQuestObjective`** — the raw base. Every custom Objective inherits directly or transitively from this.
- **`UCountingQuestObjective`** — adds a `CurrentElements` / `MaxElements` counter initialized from the Step's authored `NumElementsRequired` (plus any caller contribution at activation) and an `AddProgress` convenience that asks the Step, counts, reports progress, and completes at the threshold. Use for any objective with progress semantics.

Example implementations in `Objectives/Examples/`:

- **`UGoToQuestObjective`** — location-reach objective. Completes with a `Reached` outcome when the tracked target enters the goal.
- **`UInteractAllTargetsObjective`** — multi-target objective. Auto-discovers Trigger Components targeting the owning Step at activation via `GetTriggersTargetingThisStep`; completes when every discovered target has fired. See the header for the full adopter wiring pattern.

The reference set is expected to expand in future versions with timer, world-state-fact, and composite (ANY/ALL wrapper) objectives.

## The lifecycle contract

Three protected `BlueprintNativeEvent` methods drive the Objective lifecycle. Override in C++ or Blueprint:
```c++
    UCLASS(Blueprintable)
    class UMyObjective : public UQuestObjective
    {
        GENERATED_BODY()

    protected:
        virtual void OnObjectiveActivated_Implementation(const FQuestObjectiveAuthoredConfig& Authored,
                                                         const FQuestObjectiveRuntimeContext& Runtime) override
        {
            // Wire up listeners, subscribe to signals, store local tracking state, spawn UI, etc.
            // Authored: design-time config from the Step's UPROPERTYs (target classes/actors, element count,
            //           config asset). Owned by the Step, not the caller.
            // Runtime:  caller's IncomingParams (instigator, custom data, lineage, target overrides) plus
            //           Provenance and IncomingOutcomeTag stamped by the framework.
            // The framework does NOT merge these - compose what you need, with full provenance over which
            // values are authored vs caller-supplied.
        }

        virtual void TryCompleteObjective_Implementation(const FQuestObjectiveTriggerContext& InContext) override
        {
            // Runs for each Trigger component fire the Step lets through, and for each unit you send through
            // RequestProgress. InContext carries what came with it: TriggeredActor, Instigator, and CustomData
            // (an FInstancedStruct the trigger can populate with any shape you define - position, damage payload,
            // interaction type, whatever your game needs to pass to the completion check).

            if (/* your completion condition */)
            {
                // Trigger context from the inbound fire auto-forwards onto the completion event when omitted here.
                CompleteObjectiveWithOutcome(MyOutcomeTag);
            }
        }

        virtual void OnObjectiveDeactivated_Implementation() override
        {
            // Symmetric partner to OnObjectiveActivated. Fires on BOTH the completion path AND interruption
            // paths (the Step was deactivated, its run ended, or Resolve Quest completed it; a plain block leaves
            // the Objective running). Unsubscribe from external event sources, tear down UI handles, stop timers.
            // The Objective is still live at this point - safe to inspect state stored during activation.
            Super::OnObjectiveDeactivated_Implementation();

            // GetDeactivationReason() says which path fired, and is only meaningful inside this call.
            if (GetDeactivationReason() == EQuestObjectiveDeactivationReason::Interrupted)
            {
                // Torn down without completing. Release anything you reserved on the assumption of success.
            }
        }
    };
```
`UGoToQuestObjective`, `UInteractAllTargetsObjective` and `UKillClassQuestObjective` in `Objectives/Examples/` are working references for this pattern.

**A Step resolves once per activation, and work placed after the completion still runs.** Calling `CompleteObjectiveWithOutcome` a second time on the same activation is refused and logged - the first outcome sticks. But the nodes after a Complete Objective node are not dead ends: the Objective stays live for the rest of that frame, so a trailing `PublishTriggerSatisfied`, a cleanup publish, or any other work reaches its listeners normally. The owning Step releases the Objective at the end of the completing frame.

Ordering is yours to author. Publishing trigger-satisfied *after* completing means a watching Trigger hears Deactivated before Satisfied, because the deactivation publish rides the completion. That is visible and accountable-for, so the framework allows the arrangement rather than forbidding it.

Anything reaching the Objective after that release warns rather than failing silently. Objectives are asset-owned and have no world of their own, so `Delay` and the timer nodes are unavailable inside one - the only way to act on a later frame is a delegate bound to something world-owned. If such a callback publishes after the release, you get a warning naming the entry point instead of a call that quietly reaches nobody.

## Completion Path discovery

The editor discovers Completion Paths (Step node output pins) automatically from two sources, additive across the inheritance chain:

- **C++ subclasses**: declare `FGameplayTag` properties with the `ObjectiveOutcome` metadata specifier. Back each tag with `UE_DEFINE_GAMEPLAY_TAG` to guarantee registration before CDO construction.
```c++
  // Header
  UPROPERTY(EditDefaultsOnly, meta = (Categories = "SimpleQuest.Outcome", ObjectiveOutcome))
  FGameplayTag Outcome_Reached;

  // .cpp (file scope)
  UE_DEFINE_GAMEPLAY_TAG(Tag_Outcome_Reached, "SimpleQuest.Outcome.Reached")

  // Constructor
  Outcome_Reached = Tag_Outcome_Reached;
```
- **Blueprint subclasses**: place `Complete Objective With Outcome` K2 nodes in event graphs. Each node's OutcomeTag is discovered automatically and surfaced as an independent Path pin on the hosting Step node.

Both sources merge into a single deduplicated set - pins on the Step node reflect the union. Use "Add Call to Parent Function" on a Blueprint override to add a C++ base call to the appropriate branch.

For fully programmatic outcomes that can't be expressed as individual UPROPERTYs or K2 nodes, override `GetPossibleOutcomes()` as a fallback.

## Completion and trigger-context forwarding

Call `CompleteObjectiveWithOutcome(OutcomeTag)` from `TryCompleteObjective` (or from the Blueprint `Complete Objective With Outcome` K2 node) to signal completion. The framework:

- Auto-derives PathIdentity from the outcome tag if not explicitly specified and routes through the Step's structurally-keyed pin map.
- Auto-forwards `TriggeredActor`, `Instigator`, and `CustomData` from the last inbound trigger context to the completion event if the adopter doesn't pass them explicitly. Adopters who pass explicit attribution win; the framework-owned `OriginatingTriggerComponent` is force-overridden from the last trigger context (immune to adopter mutation, guaranteeing the publishing trigger component receives its own feedback).

## Progress and refusal

- **`RequestProgress(Context)`** - send one unit of the Objective's own input: a signal, a fact, a timer, anything that isn't a Trigger component's fire. The Step answers by the same rules as a fire. If the unit passes, `TryCompleteObjective` runs with your context and counts it, so one override handles both kinds of input. If it's refused, nothing is counted, **Progress Refused** says why, and the call returns false. Don't call it from inside `TryCompleteObjective`; that's the function it runs.
- **`ReportProgress(ProgressContext)`** - broadcast an explicit progress signal. The framework never auto-fires incremental progress reporting. Objectives with per-fire progress semantics call this explicitly. Binary objectives never call it and listeners receive zero progress events, no event-shape filtering needed at the listener side. A Blocked Step refuses the report.
- **`RefuseTrigger(RefusalReason, TriggerContext)`** - decline a trigger fire that reached the Objective but didn't satisfy game-logic conditions (wrong actor, missing item, wrong phase). Publishes a refused-response event on the Step's channel so trigger actors can surface the refusal to UI or audio rather than silently dropping it.

## Save/load hooks

Objectives that carry durable per-instance progress (a counter, a phase index, a partial state) override two virtuals:
```c++
    virtual FSimpleQuestObjectiveSaveState CaptureObjectiveState() const override;
    virtual void RestoreObjectiveState(const FSimpleQuestObjectiveSaveState& State) override;
```
Base returns empty / no-op because a stateless Objective needs nothing. Capture runs at save. Restore runs *after* the Objective has been rebuilt on load (which resets it), so the override re-applies the saved values. `UCountingQuestObjective` overrides these to persist its counter as a reference example. For the save itself, see [Saving and loading](BuildingYourFirstProgression.md#saving-and-loading).

Applying a snapshot replaces the session rather than merging into it: any run in progress ends first, so a running Objective hears `OnObjectiveDeactivated` with reason `Interrupted` before the save's Objectives are rebuilt. Unsubscribe there, and keep anything that reads as a failure out of that path.

## When to write a custom Objective vs use a reference

Use the shipped references when they fit: `UCountingQuestObjective` handles a substantial fraction of "N of X" completion patterns, `UGoToQuestObjective` and `UInteractAllTargetsObjective` cover their respective shapes.

Write a custom Objective when your completion condition depends on a game-specific event source the references don't cover: dialogue beats, GAS ability uses, inventory changes, faction reputation thresholds, cooldown expirations, weather changes, AI brain transitions - anything your game publishes as an event the framework doesn't know about. The custom Objective is where you bridge that event source into the progression pipeline.

Common patterns you'll likely write:

- **Signal-observer** — subscribe to a specific tag-channeled signal your game publishes, apply your own completion logic.
- **Timer-based** — start a `FTimerManager` handle in `OnObjectiveActivated`, complete on expiry.
- **World-state-fact-based** — subscribe to a specific WorldState fact tag, complete when it appears or disappears.
- **Composite** — wrap other Objectives with ANY/ALL semantics for cases the graph combinators don't cover cleanly.

**Send each unit of input through `RequestProgress`.** The Step then treats it like a Trigger component's fire: it's refused while the Step is Blocked and, under Gate Progression, while its prerequisites are unmet. `UCountingQuestObjective::AddProgress` asks the same question before it counts, so you can also call it directly from your own event.

An Objective that completes without asking is still gated:

- **While its Step is Blocked, the completion is refused.** **Progress Refused** goes out, the Objective keeps running, and it can complete once the block is cleared. Clearing the block doesn't replay the refused completion, so an Objective whose input comes only once, such as a one-shot timer, has to try again itself, for example when the Step's `FQuestUnblockedEvent` arrives. Nodes placed after Complete Objective run either way; check `HasCompleted` if they should run only when it went through.
- **While its Step's prerequisites are unmet, the completion waits,** under either Gate Mode, and goes through the moment they hold.

Future versions ship reference implementations for the timer, world-state-fact, and composite patterns. Until then they're straightforward to write against the base class.

# Extending SimpleQuest

*Part of the [SimpleQuest documentation](../README.md#documentation).*

**Reach for the variation points first.** Most of what looks like it needs new code is already a knob, and the rest of the documentation is largely a tour of them: [Objectives](Objectives.md) compose authored config with runtime context before you subclass anything, and the shipped references cover common shapes; named outcomes and [Completion Path discovery](Objectives.md#completion-path-discovery) let a single Step branch as many ways as you author without code; [prerequisite composition and reusable Rules](BuildingYourFirstProgression.md#2-author-the-graph) express gating as data; [rewards](Features.md) are adapters that self-configure from completion context and broadcast to whoever is listening; the Giver, Observer, Trigger, and Reward Recipient [components](BuildingYourFirstProgression.md#5-attach-components-to-actors) each carry their own settings; [**Observe Quest Lifecycle** and the C++ subscription library](ReactingToQuestEvents.md) let anything in your game react without the framework knowing it exists; and a [Mapping asset](DataResolver.md#reading-a-studios-own-data) reshapes foreign data without a line of code. Between those and [Configuration](Configuration.md), most projects never need what follows.

This section is for when those genuinely aren't enough - when you need the framework itself to *behave* differently rather than be configured differently. Three tiers, matched to the scope of the change:

## Tier 1 — Self-describing node types (subclass + override)

Add a new quest node type by subclassing the relevant editor base class and overriding classification virtuals (`IsExitNode`, `IsContentNode`, `IsPassThroughNode`, etc.). Traversal, schema validation, and compilation all read these virtuals - no registration required. Matches Unreal's native pattern for extending `UK2Node` or `UEdGraphNode`.

## Tier 2 — Registered seams (subclass + register)

Two seams take a registration from your module: one replaces a default, the other adds alongside it.

**Graph walk rules are replaceable.** `FQuestlineGraphTraversalPolicy` encapsulates classification decisions used during graph traversal and compilation. Subclass it and register your subclass via `ISimpleQuestEditorModule` to override classification project-wide. Useful for projects with bespoke node-type behavior that differs from the defaults.

**Data formats register additively.** `FQuestDataFormatRegistry::RegisterFormat` *adds* a format alongside the shipped TSV and JSON rather than replacing anything, so any number coexist and each source selects one by name. Implement `ISimpleQuestDataFormat` and register from your editor module's startup - see [Data Resolver](DataResolver.md) for the interface and what a provider is responsible for. Used when your data is in a format the framework doesn't already read - a Mapping asset covers the other case, where the file type is one of those but the *columns* are yours.

## Tier 3 — Factory-registered algorithms (subclass + register factory)

For full algorithmic replacement. Subclass `FQuestlineGraphCompiler` and register via `ISimpleQuestEditorModule::RegisterCompilerFactory` to take over the entire pipeline. Use when the compilation algorithm itself must change.

## Custom Orchestration

Subclass `UQuestManagerSubsystem` (C++ or Blueprint) and set it as the configured class in **Project Settings > Plugins > Simple Quest > QuestManagerClass**. Override lifecycle hooks to add analytics, integrate save systems, or inject custom activation logic without touching plugin source.

### New Game and custom progress

* Call `ResetQuestState` when starting a new playthrough. It clears quest history, quest time and shared game facts together. Restore profile unlocks separately. For a quest-only restart, C++ callers can use `Manager->ResetQuestsOnly()`. Both operations respect projections reserved by other owners.
* Use `RestoreSharedFacts` for an explicit shared-only import. Check `TryRestoreFacts` and its failure reason when replacing a whole map. Do not overwrite facts reserved by a live subsystem.
* A Blueprint adapter can call `RestoreObjectiveState` on the current counting objective. It restores silently, clamping the saved count to the current maximum. Call the parent implementation from an override to retain that behavior. A released or completed objective cannot change its count. Acquire the current objective again after a load.
* Use the quest API for game commands. A direct completion delegate describes an accepted outcome, including when another listener closed that run. A retired listener may release resources. It cannot issue commands to the replacement run through that delivery.

### Saving with other participants

C++ subclasses can call `Super::CaptureObjectiveStates()` and `Super::CaptureDeferredActivations()` independently to inspect current work. Both read the same placements as full capture. These partial views do not authorize writing a save.

When building either map in an override, use the protected `GetNodeSaveKey(*Node)` on the registered node (the owning step for objective progress). During capture, a legacy `GetQuestGuid()` key is accepted only for a single saved placement. Unknown keys, ambiguous keys and two records for the same placement reject the snapshot. This conversion never runs when loading a v3 file.

In an objective subclass, call `ReportProgress`, `CompleteObjectiveWithOutcome` or `RefuseTrigger` to update the owning step and notify observers. Native extensions can also broadcast the objective's public delegates for progress, refusal, trigger deactivation, trigger satisfaction or completion. The active step receives each publication once through a binding on that objective. A retired objective cannot signal its replacement. Both completion routes share validation and resolve the step at most once. Prefer the helpers for trigger attribution and forwarding data. They still reach the owner if the public bindings have been cleared.

For a snapshot alone, check `TryCaptureWithoutAdvancing`. If player or world serializers can call back into the game after the quest read, use the manager's synchronous `TryPrepareSave` instead. The QuickStart adapter illustrates this sequence.

1. Prepare the payload and serialize it to memory inside the callback. The callback receives the snapshot once. Return false on a failed preparation or an incompatible destination.
2. Write the prepared bytes immediately on `Captured`. Any interval with additional game code requires a fresh attempt. Changes in unrelated systems must be tracked by those systems.
3. Discard the buffer on `Busy` or `Unavailable`. On `Busy` wait for the operation or hold to finish before requesting a fresh snapshot. A rejected load at the manager blocks writes to every slot until a successful restore or explicit reset. A file rejected by the adapter before reaching the manager does not latch that session-wide refusal.

Version 3 records reversible placement flags alongside the state facts they contribute. A linked placement can contribute to multiple addresses. Several placements can legitimately share one alias. Only a known owner requires an exact count at its own address. A block created before registration can exist without a placement record.

### Graph extensions

Register a traversal policy once with the editor module. The schema and compiler consult it for subsequent walks, even if the graph is already open. Override the compiler's routing hook for custom execution semantics. An unresolved supported connection fails compilation and preserves the last published graph. For import and tag persistence, consult the implementation's plan and save hooks. The base batch interface alone does not guarantee package-save deferral.

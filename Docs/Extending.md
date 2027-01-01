# Extending SimpleQuest

*Part of the [SimpleQuest documentation](../README.md#documentation).*

**Reach for the variation points first.** Most of what looks like it needs new code is already a knob, and the rest of the documentation is largely a tour of them: [Objectives](Objectives.md) compose authored config with runtime context before you subclass anything, and the shipped references cover common shapes; named outcomes and [Completion Path discovery](Objectives.md#completion-path-discovery) let a single Step branch as many ways as you author without code; [prerequisite composition and reusable Rules](BuildingYourFirstProgression.md#2-author-the-graph) express gating as data; [rewards](Features.md) are adapters that self-configure from completion context and broadcast to whoever is listening; the Giver, Observer, Trigger, and Reward Recipient [components](BuildingYourFirstProgression.md#5-attach-components-to-actors) each carry their own settings; [**Observe Quest Lifecycle** and the C++ subscription library](ReactingToQuestEvents.md) let anything in your game react without the framework knowing it exists; and a [Mapping asset](DataResolver.md#reading-a-studios-own-data) reshapes foreign data without a line of code. Between those and [Configuration](Configuration.md), most projects never need what follows.

This section is for when those genuinely aren't enough - when you need the framework itself to *behave* differently rather than be configured differently. Three tiers, matched to the scope of the change:

## Tier 1 — Self-describing node types (subclass + override)

Add a new quest node type by subclassing the relevant editor base class and overriding classification virtuals (`IsExitNode`, `IsContentNode`, `IsPassThroughNode`, etc.). Traversal, schema validation, and compilation all read these virtuals - no registration required. Matches Unreal's native pattern for extending `UK2Node` or `UEdGraphNode`.

If your node does something at runtime and then passes activation on, call `WorkThenForward` from `ActivateInternal` and do the work in `DoWork`. A game that is saved partway through then carries on with the rest after a load. Work done in `ActivateInternal` itself isn't carried on. `ActivateInternal` and `DoWork` are each handed an `FQuestNodeCall`: ask it for the world, the quest manager, and the other subsystems of the game your node is working for, and pass it on to `WorkThenForward`. Both functions are `const`, as every function a game calls on a node is: one compiled node serves every game in the process, so it keeps nothing of its own from one call to the next. Keep what your node needs for one game where that game owns it, such as a fact in World State.

## Tier 2 — Registered seams (subclass + register)

Two seams take a registration from your module: one replaces a default, the other adds alongside it.

**Graph walk rules are replaceable.** `FQuestlineGraphTraversalPolicy` encapsulates classification decisions used during graph traversal and compilation. Subclass it and register your subclass via `ISimpleQuestEditorModule` to override classification project-wide. Useful for projects with bespoke node-type behavior that differs from the defaults.

**Data formats register additively.** `FQuestDataFormatRegistry::RegisterFormat` *adds* a format alongside the shipped TSV and JSON rather than replacing anything, so any number coexist and each source selects one by name. Implement `ISimpleQuestDataFormat` and register from your editor module's startup - see [Data Resolver](DataResolver.md) for the interface and what a provider is responsible for. Used when your data is in a format the framework doesn't already read - a Mapping asset covers the other case, where the file type is one of those but the *columns* are yours.

## Tier 3 — Factory-registered algorithms (subclass + register factory)

For full algorithmic replacement. Subclass `FQuestlineGraphCompiler` and register via `ISimpleQuestEditorModule::RegisterCompilerFactory` to take over the entire pipeline. Use when the compilation algorithm itself must change.

## Custom Orchestration

Subclass `UQuestManagerSubsystem` in C++ and set it as the configured class in **Project Settings > Plugins > Simple Quest > QuestManagerClass**. Its lifecycle hooks are C++ virtual functions: override them to add analytics, integrate save systems, or inject custom activation logic without touching plugin source. A Blueprint subclass can be set as the configured class too, but none of the hooks can be overridden from Blueprint.

A subclass can also describe a questline without running it. `DescribeQuestlineGraph` fills in what the Quest State subsystem's queries and catch-up read about a questline (each quest's tag, its display data, and its place in the order) and registers nothing, so the questline can't run in that game instance. `GetRootQuestlineAssets` lists the compiled questlines that no other questline places, which are the ones to describe; it returns nothing until the asset registry has finished scanning. Use the pair for a game that shows quests that run somewhere else.

To carry what happens to somewhere else (a log, a replay, another machine), SimpleCore has two delegates for tools. `USignalSubsystem::OnMessagePublished` is called once for every publish, before its subscribers, with the channels it went out on. `UWorldStateSubsystem::OnFactWritten` is called for every change to a fact's count as it is made, with the new count and whether the store publishes a fact event for it. Every quest event goes out on that bus and every quest state fact is written to that store, so the two hear both, in the order they happen. Gameplay code subscribes to a channel or a fact instead. Both are C++ only.

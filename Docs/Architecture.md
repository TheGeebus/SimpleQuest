# Architecture

*Part of the [SimpleQuest documentation](../README.md#documentation).*

SimpleQuest is an event-driven progression framework. Systems publish tagged events to an event bus. Stateful Objectives observe those events, decide when they're complete, and emit tagged outcomes that drive graph transitions and rewards.

```
                 Your Game
                      |
       +--------------+--------------+
       |              |              |
    Combat        Dialogue       Triggers
       |              |              |
       +------>  Event Bus <---------+
                (SimpleCore)
                      |
       +--------------+--------------+
       |              |              |
 Objective A    Objective B    Objective C
       |              |              |
       +-----> Outcome Tags <--------+
                      |
                      v
              Questline Graph
                      |
        +-------------+-------------+
        |                           |
   Next Objectives             Rewards

```

## Compiler

Editor-side compilation translates authored graphs into runtime node instances and compiled Gameplay Tags, registered native at game start. The compiler is factory-registered via `ISimpleQuestEditorModule::RegisterCompilerFactory` - subclass `FQuestlineGraphCompiler` and register your factory to replace the pipeline wholesale. The default compiler supports LinkedQuestline expansion, named outcomes, prerequisite expression flattening, and cross-graph signal resolution.

## Runtime

`UQuestManagerSubsystem` orchestrates activation, deactivation, prerequisite monitoring, and quest lifecycle events. Scoped to `GameInstance` so quest state persists across level transitions. Every quest node carries a stable `QuestGuid` (save identity) and `QuestTag` (routing identity) - GUIDs survive rename operations, tags resolve to specific nodes on load.

## Coordination layer (SimpleCore)

`USignalSubsystem` and `UWorldStateSubsystem` provide the underlying tag routing and fact storage. SimpleQuest is a consumer of these subsystems - it does not implement its own event bus or state store. Any system in your project can use the same coordination primitives without touching SimpleQuest.

---

## Two-Plugin Architecture

SimpleQuest is built on SimpleCore. SimpleCore has zero knowledge of quests - it's a standalone coordination layer that any plugin or project system can use. It has [its own documentation](../Plugins/SimpleCore/README.md).

### SimpleCore

Foundational coordination layer. Runtime and editor modules.

- **`USignalSubsystem`** — gameplay-tag-routed event bus. Publishers send events on a tag, and the bus delivers them to subscribers bound on that tag or any ancestor tag in the hierarchy. Each callback receives the original published tag, so a subscriber on a parent tag knows which descendant fired. When the same logical event publishes under multiple tags simultaneously (a common case with linked questlines, where one node carries both its standalone tag and inlining-context aliases), the bus collapses delivery so each subscriber gets exactly one callback, not one per matching tag. A C++ subscription can carry one bound value that the bus hands back to its handler. Each bound value counts as its own subscriber, so one object can listen on behalf of many things and be told which one each callback is for. Compared to the `GameplayMessageRouter` plugin from Epic's Lyra sample: both handle hierarchical tag-keyed routing, and `USignalSubsystem` adds multi-branch publish with cross-branch deduplication for the case where a single logical event carries multiple tags simultaneously.
- **`UWorldStateSubsystem`** — queryable, gameplay-tag-keyed fact store with integer reference counts. Add a fact, query whether it's present, remove it. Transition events fire when a fact appears (count goes 0→1) or disappears (1→0), so subscribers can react to state changes without polling. Components that register late read current truth directly - safe for streaming, dynamic spawn, and save game restoration.
- **`SimpleCoreEditor`** — editor module. Provides the Facts Panel - a dockable host for fact-registry views, shipping with the World State view - and the PIE debug channel. Other plugins register their own views into the same panel; SimpleQuest adds Quest State. Usable without SimpleQuest.

### SimpleQuest

Game progression framework. Runtime and editor modules, with an optional Electronic Nodes integration module (not affiliated).

- **Tag-addressed runtime** — Every compiled quest node is a `UObject` addressed by a `FGameplayTag`. The manager subsystem, components, and event bus all route by tag. Tags are automatically generated and registered on graph compilation. Write the progression, compile, and the tags appear in UE's Gameplay Tag Manager.
- **Pull-based prerequisite activation** — Quest nodes waiting on prerequisites subscribe to the relevant World State fact tags. When all conditions are met, the node activates. No polling, no ticking.
- **Hierarchical catch-up for late subscribers** — Givers, observers, and `Observe Quest Lifecycle` Blueprint nodes that register after a quest event has already fired receive the recorded state immediately: original outcome, prerequisite snapshot, blocker information, the giver actor that initiated activation, the activation source (giver / cascade / external API / initial entry), and any activation parameters. Subscriptions bound on a parent tag (e.g. `SimpleQuest.Questline.MyArc`) fan out to every known descendant on bind, mirroring the live bus's hierarchical delivery for catch-up.
- **Two-layer state architecture** — World State answers "did it happen?" with boolean fact storage. `UQuestStateSubsystem` answers "what's the structured detail?" with rich event records, the same data the save/load system uses to reconstruct a session. The manager subsystem owns all writes. `UQuestStateSubsystem` is the public read surface.
- **Outcome-filtered observers** — An observer component can filter which outcomes it responds to. An empty filter means all outcomes.
- **Adapter-based rewards** — A reward is a `UQuestRewardBase` subclass that computes a grant from the completion context and hands it out - the framework doesn't dictate what a reward *is*. Grants publish on a reward-type channel, and a `UQuestRewardRecipientComponent` receives the types it watches, hierarchically. Advertised-reward queries surface what a completion (or a whole questline) pays without granting it, live or straight off an unstarted asset. Reference rewards ship for the common cases (experience, currency, loot table, recipient-scaled value). Rewards compose without new classes: a Reward Set defines a bundle once for many placements and can include other sets, while modifiers on a reward scale, cap, redirect or withhold what it grants - and apply to the advertised preview as well, so a capped reward advertises the capped number.

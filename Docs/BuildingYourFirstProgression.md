# Building your first progression

*Part of the [SimpleQuest documentation](../README.md#documentation).*

The same steps the QuickStart's own chapters were built with.

## 1. Create a Questline Graph asset

Right-click in the Content Browser and select **SimpleQuest > Questline Graph**. This creates a `UQuestlineGraph` asset containing an empty editor graph with only an Entry node. The "Entered" pin will pass an activation signal to any connected nodes when this Questline activates.

## 2. Author the graph

Open the asset to launch the graph editor. From Entry, drag off a wire and place a **Step** node. Questlines are composed of ordered Step nodes with inline objective class pickers. Drop the objective type from the Step widget, assign targets and parameters, and wire completion paths to downstream paths.

Objective choice is where your game's specific gameplay meets the framework. The Step's inline picker lists the reference Objectives shipped in the plugin (counting-based, location-reach, multi-target interaction) plus any you author for your own event sources. See [Objectives](Objectives.md) for the lifecycle model and how to author your own.

Completion Path pins (or simply "Path" pins, which are always an output) connected to Activation pins (always an input) automatically create Activation wires - the standard solid blueprint wire, indicating the connection represents the flow of execution and dictates the order and timing of node activations. Connections between Path output pins and Prerequisite input pins automatically create dashed Prerequisite wires, indicating that progression is contingent on a given completion path.

**Solid wires carry activation. Dashed wires carry prerequisites.**

When a content node receives an activation signal, it first activates any Givers watching that node.  If there are no Givers, what happens next depends on the node. A Quest or Linked Questline node checks any attached prerequisite expression. If the prerequisite is satisfied - or if there is no connected prerequisite wire - the node Starts, entering the Live state. If it remains unsatisfied, the node waits, and Starts automatically the moment the prerequisite is fulfilled; no additional signalling is needed.

A Step Starts right away, and its prerequisites gate it while it is Live instead. Under either setting of the Step's **Prerequisite Gate Mode**, it never completes while its prerequisites are unmet: if its Objective finishes first, the completion waits and goes through the moment they hold. **Gate Progression**, the default, also refuses input until then: its Trigger components' fires, and whatever its Objective sends through **Request Progress**. **Progress Refused** says why, and the player fires again once they hold. Under **Gate Completion** all input counts, and only the completion waits. A Blocked Step makes no progress under either setting: its input is refused, and so is its completion. Clearing the block replays nothing; the player fires again, or the Objective completes again.

A Giver will similarly give a quest only if any attached prerequisite condition is satisfied. However, satisfying the prerequisite does not then cause the quest to Start. Instead, it goes into the Enabled state, where the Giver may then successfully give the quest, which Starts it. A Blocked quest works the same way: the Giver still offers it, but it isn't Enabled, and can't be given, until the block is cleared. The give is an extra, earlier check: once a given Step is Live, its Gate Mode keeps applying, so a Step whose prerequisites stop holding after the give is gated like any other.

Activated, Enabled, and Started are thus distinct lifecycle states. Activated means any activation signal has been received but the node is not yet Started. Enabled means it has a giver who may now Start it. Started means it is now Live and can further progress.

Useful constructs as your graph grows:
- **Quest** — a node that contains another graph with its own nodes and that has its own independent tag address, which nests in the parent questline - much like animation state machines that can nest within each other. Double-click to open the contained graph. Use the Questline Outliner panel or the breadcrumbs at the top of the graph editor panel to return to the parent level.
- **AND / OR / NOT combinators** — wire into any node's `Prerequisites` pin to gate activation on a boolean expression.
- **Prerequisite Rule Entry / Exit** — define a named rule once; reference it from multiple content nodes without duplication.
- **Prerequisite Fact Tag** — gate on any World State fact tag. Decoupled from graph topology, so you can compose with any UE gameplay system that tracks tag-keyed state (faction reputation, inventory, system flags).
- **Prerequisite Outcome** — gate on a context-free outcome tag. Satisfied when any quest resolves with the picked outcome, regardless of which quest produced it.
- **Prereq Gate** — gate an activation cascade on a prerequisite expression as a standalone, graph-visible primitive. Handles "satisfy these conditions in any order, then proceed" without wiring a phantom downstream quest just to borrow its prereq gating.
- **Add / Remove / Clear Facts** — write World State facts directly from the questline graph, so a graph both reacts to and produces the shared tag-keyed state any other system (or another questline) can gate on.
- **Activation Group Entry / Exit** — many-to-many node activation topology without per-wire bookkeeping.
- **LinkedQuestline** — reference another questline asset inline; the compiler expands it, and the node's Completion Path pins stay synchronized with the linked graph's Outcome nodes.
- **Grant Rewards** — drop onto any completion path (after a step, on a specific outcome, or on Any Outcome) to grant one or more rewards when the flow reaches it; its output continues the flow. Configure each reward inline, or author your own reward type. A questline can also carry its own completion rewards in its details panel, keyed by outcome, which fire whenever it completes - standalone or embedded in another questline.

The Questline Outliner tab, Group Examiner, and Prereq Expression Examiner panels all provide read-only inspection of the graph's structure, particularly useful as graphs grow beyond a single screen.

## 3. Compile the graph

Hit the **Compile** button on the graph editor toolbar (or **Compile All** from the editor's main menu). The compiler generates runtime node instances and registers the required Gameplay Tags. Errors and warnings appear in the message log with clickable navigation to the offending node.

Compile also propagates any tag renames from this session. If you renamed a quest node or asset, references in Blueprints, components, data assets, data tables, and custom struct fields update on this compile. Assets that weren't loaded at rename time heal on next load and flag for save. The editor blocks renames that would silently rebind an active subscription to a different node - protection against the quiet "wrong-listener" bug.

## 4. Activate at runtime

Call `USimpleQuestBlueprintLibrary::StartQuestline(UQuestlineGraph*)` from any startup hook of your choosing - player pawn `BeginPlay`, GameMode `BeginPlay`, a custom GameInstance subsystem, a dialogue trigger, save-load rehydration, level-streaming callback, etc. One pattern serves static startup, procedural orchestration, and dynamic activation alike.

The QuickStart shows the simplest shape: a pedestal in the first room calls `Start Questline(QL_QuickStart)` when the player interacts with it, so the tutorial's own start is a witnessed quest event rather than something that happened before the player arrived.

Quest state lives on the `GameInstance`, so progression carries across level changes, and SimpleQuest doesn't decide what a level change means: that's yours to define. For a questline that lives entirely inside one level, call `End Questline Run` from that level's `EndPlay`, once for each questline the level owns. It stops everything the run has in progress, fires nothing wired to a Deactivated output, and keeps the history, so anything you derive from it survives. Turn on **Resettable Replay** at the questline level if it's meant to run again. For a new game from your menus, `Reset Quest State` clears World State and quest history without restarting.

If you need custom orchestration logic (analytics, save integration, bespoke activation gating), subclass `UQuestManagerSubsystem` and register your subclass under **Project Settings > Plugins > Simple Quest > QuestManagerClass**. The default native class works without configuration.

### Completing a quest yourself

Call **Resolve Quest** to complete a Step, a Quest, or a questline from your own code or Blueprints, for example when a cutscene wraps up a chapter. It completes with the outcome you pass, as if it had finished on its own: its rewards are granted, and what comes next starts.

| The quest is                   | By default                                                                                            | With **Force Forward Activation** checked |
|--------------------------------|-------------------------------------------------------------------------------------------------------|-------------------------------------------|
| Running, or offered by a Giver | It completes now, or as soon as its prerequisites are met.                                            | It completes now.                         |
| Not activated yet              | The outcome is stored. When something activates the quest, it completes with that outcome right away. | It is activated and completes now.        |
| Already finished               | Nothing happens, and the log shows a Warning.                                                         | It completes again, rewards included.     |
| Blocked                        | The call is refused. Clear the block first.                                                           | The call is refused, the same way.        |

- **What was still running inside a Quest is ended first.** Every Step and Quest in it that is still active publishes `On Deactivated`, and nothing wired to its Deactivated output fires. A running Objective is told it was Interrupted, and so is the Objective of a running Step you complete this way.
- **A stored outcome is part of your save.** It stays until the quest is activated, or until `End Questline Run` or `Reset Quest State` clears it. Calling Resolve Quest again replaces it.
- **A hold still delays what comes next.** If `Hold Quest Advancement` is on for the quest, it completes and the hold keeps back what it leads to. Force Forward Activation goes through that hold.
- **For a Linked Questline, you can pass the tag of the questline or of the node that places it.** If the questline is placed more than once, use the node's tag, because the questline's own tag doesn't say which one you mean.

### Blocking a quest

Block a Step, a Quest, or a questline to lock it, for example when the player sides with a rival faction. Use the **Set Blocked** and **Clear Blocked** nodes in a graph, or call **Set Quest Blocked** and **Clear Quest Blocked** from your own code or Blueprints.

| The quest is                   | While it is Blocked                                                 | When the block is cleared                            |
|--------------------------------|---------------------------------------------------------------------|------------------------------------------------------|
| Not activated yet              | It can't start: `On Activation Failed`. A Giver can still offer it. | Nothing starts by itself. Activate it again.         |
| A Quest awaiting prerequisites | It keeps waiting, even if they are met.                             | It starts, once they are met.                        |
| Offered by a Giver             | The offer stays, and every give is refused with `On Give Blocked`.  | It can be given again, if its prerequisites are met. |
| Running                        | It stays running, but it can't progress or complete.                | It carries on from where it was.                     |

- **Blocking a Quest blocks everything inside it,** at any depth, and unblocking it clears everything inside, even a Step you blocked on its own. To reach only the Quest you name, turn off **Block Inner Graphs** or **Unblock Inner Graphs**. If you need a lock on a Step that survives this, give the Step a prerequisite instead.
- **With Block Inner Graphs off, what is already running inside goes on.** If it reaches the Quest's exit, the Quest completes once the block is cleared. Turn it off for a Set Blocked node that sits inside the Quest it blocks, or what follows the node is blocked too.
- **What a block refuses isn't tried again.** To pause what a quest leads to and then let it go on, use `Hold Quest Advancement`. To end a quest instead of locking it, use `Deactivate Quest`, or check **Also Deactivate** to do both. See [Deactivating a quest](#deactivating-a-quest) for what that ends inside a Quest.
- **For a Linked Questline, the tags work as they do for Resolve Quest above.** Pass the questline's tag or the node's, but only the node's if the questline is placed more than once.

### Deactivating a quest

Deactivate a Step, a Quest, or a questline to end it without completing it, for example when the player abandons a contract. Use the **Deactivate Quest** node in a graph, or call **Deactivate Quest** from your own code or Blueprints. It can be activated again later.

A Step ends right away: its Objective is told it was Interrupted, observers hear `On Deactivated`, and whatever its Deactivated output is wired to happens.

A Quest, or a questline, is only as active as what is inside it, so there are two ways to deactivate one. By default its graph decides what ends. **Deactivate Inner Graphs** is the override, and it is off unless you check it.

|                                        | By default                                                                                                   | With **Deactivate Inner Graphs** checked                   |
|----------------------------------------|--------------------------------------------------------------------------------------------------------------|------------------------------------------------------------|
| What is stopped                        | Whatever the Quest's Deactivated output is wired to stop, on the Quest node and on the Start node inside it. | Every Step and Quest inside it, at any depth.              |
| What observers hear                    | `On Deactivated` for each one a wire stopped. Then for the Quest, if nothing inside is still running.        | `On Deactivated` for each one that was running, then for the Quest. |
| Deactivated outputs                    | Each one that was stopped follows its own. The Quest starts what its output is wired to start.               | None are followed, on the Quest or on anything inside it.  |
| Something inside is still running      | The Quest stays as it was, and the log says what kept it running.                                            | Doesn't happen.                                            |

- **By default, the Start node's Deactivated output is where you decide what a deactivation ends.** Inside the Quest's graph, wire it to the Deactivate input of each Step that should stop, and to the Activate input of anything that should start, such as a Step that plays the abandonment. A Step you don't wire keeps running. If the output starts a Step inside the same Quest, the Quest is deactivated and then runs again with that Step, and it is no longer Deactivated.
- **A Quest isn't deactivated while something inside it is running or offered by a Giver.** Nobody hears `On Deactivated` for it, it doesn't get the Deactivated fact, and it can't be saved as both running and deactivated. There is no event for this. The log has one line, in `LogSimpleQuestActivation`, that names the Steps that kept it running. What its Deactivated output starts still starts.
- **Deactivate Inner Graphs ignores the wiring.** Every running Objective inside is told it was Interrupted. Each Step and Quest inside publishes `On Deactivated` with the source Run Ended, as it does when `Resolve Quest` or `End Questline Run` ends it, and the Quest publishes its own last. Nothing wired to a Deactivated output happens, for the Quest or for anything inside, so use it when you want the Quest gone and nothing else.
- **A wire into a Quest's Deactivate input works the default way.** So does a Deactivate Quest node with the box unchecked, and so does the Blueprint call unless you pass Deactivate Inner Graphs.
- **Set Blocked with Also Deactivate Targets reaches as far as its block.** With Block Inner Graphs on, it ends everything inside the Quest too. With it off, the Quest's graph decides.
- **On a Quest that isn't active,** the default only passes the deactivation on to what its Deactivated output is wired to stop, and Deactivate Inner Graphs does nothing.
- **For a Linked Questline, the tags work as they do for Resolve Quest above.**

### Saving and loading

**Capture Quest State** returns everything SimpleQuest needs to put the game back: quest facts, history, the questlines in play, and what is still waiting. Store that struct in your own `USaveGame`. When you load, call one of these instead of starting your questlines:

| When you load                      | Call                                                                                                          |
|------------------------------------|---------------------------------------------------------------------------------------------------------------|
| You stay in the same level         | **Restore Quest State**                                                                                       |
| You open another level             | **Apply Quest Snapshot** before you open it, with **Restore On Next Level Load** checked                      |
| You decide when the questlines run | **Apply Quest Snapshot** before you open the level, then **Restore Quest Graphs** in it when you're ready     |

- **Save whenever you like, even inside a quest event.** An autosave on `On Completed` is fine. The quests it leads to, the rewards still to be granted, and the facts still to be added all follow after the load.
- **Only SimpleQuest's own work carries on.** What your handler does after Capture Quest State isn't part of the save, so make it the last thing the handler does.
- **An event isn't sent twice.** If the save falls while an event is going out, listeners that hadn't heard it yet don't get it after the load. A component or an Observe Quest Lifecycle node that registers after the load catches up as usual.
- **Holds aren't saved.** The game you are playing keeps them. In the one you load, whatever they delayed goes ahead.

An Objective that keeps its own progress saves it through [two functions](Objectives.md#saveload-hooks).

## 5. Attach components to actors

| Component                 | Attach to                      | Purpose                                                                                           |
|---------------------------|--------------------------------|---------------------------------------------------------------------------------------------------|
| `UQuestGiverComponent`    | NPC Actor                      | Offers and activates quests on interaction                                                        |
| `UQuestTriggerComponent`  | Enemy, item, or location Actor | Publishes trigger fires; receives per-fire response, structural-block, and per-lifecycle feedback |
| `UQuestObserverComponent` | Any Actor                      | Receives lifecycle events for one or more quests                                                  |

## 6. Inspect during PIE

Start Play In Editor. The graph panel shows per-state colored halos on content nodes (active, completed, blocked, etc.). Open **Tools > Debug > Facts Panel** and pick a view: **World State** is a searchable live list of every asserted fact, including the per-node lifecycle facts the framework writes; **Quest State** holds the detail a fact can't - each resolution with its outcome, time, and source; each entry with where it came from; and the prerequisite status of anything waiting on a giver, and of every running Step that has prerequisites. Every menu invocation opens a fresh panel, so the two views can sit side by side. Hover any leaf in the Prereq Examiner to see whether it's satisfied, unsatisfied, or in-progress.

## 7. Catch authoring drift

Two surfaces catch broken or stale tag references the compiler can't flag on its own:

- **Validate Tags** (questline graph editor toolbar) — project-wide scan for prerequisite conditions pointing at missing fact tags, Rule Exits pointing at missing Rule Entries, and Rule Entries that no Exit references. Results go to the **Quest Validator** message log with per-node navigation tokens. Read-only; never modifies assets.
- **Stale Quest Tags** (Tools > Debug) — lists quest-component tag references whose target isn't registered in the runtime tag manager. **Scan Loaded** typically runs in under a second; **Full Project Scan** also covers Actor Blueprint defaults and unloaded levels (including World Partition). Per-row badges indicate whether each entry came from a loaded actor, a Blueprint default, or an unloaded level, with matching navigation: **Find** frames a loaded actor in the level, **Open BP** opens a Blueprint editor, **Open Level** loads the containing map. Per-row Clear works on every source; multi-select + Clear Selected wraps a confirmation dialog and atomic undo. Affected packages roll into a panel-header **Save All Modified** button. A headless commandlet variant supports CI gating - `UnrealEditor-Cmd.exe <project>.uproject -run=StaleQuestTagsScan -OutputJson=<path>` writes structured JSON and returns `0` (clean) / `1` (stale found) / `2` (the scan could not complete - including when a level or actor Blueprint fails to load, since anything it could not open it never checked). The exit code is the scan's own: an error logged elsewhere in the process, such as an engine deprecation, does not change it. A Windows `.bat` wrapper at `Scripts/RunStaleQuestTagsScan.bat` is included for convenience; in PowerShell, quote the argument (`'-OutputJson=results.json'`), because PowerShell splits an unquoted one at the dot.

Both are pull-based: you open them, review, decide. Neither runs automatically or modifies data without an explicit click.

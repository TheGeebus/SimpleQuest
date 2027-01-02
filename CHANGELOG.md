# Changelog

All notable changes to SimpleQuest will be documented here.
Format loosely follows [Keep a Changelog](https://keepachangelog.com/en/1.0.0/).

---

## [Unreleased]

This release grew out of two pull requests,
[#28](https://github.com/TheGeebus/SimpleQuest/pull/28) and
[#29](https://github.com/TheGeebus/SimpleQuest/pull/29), the second of which
proposed building questline authoring on Unreal's own graph-editing code.
Checking their concerns against SimpleQuest's own code confirmed four bugs and
one real gap. The bugs: Reward Sets escaped a compile check, adding or
removing a condition pin couldn't be undone, Back and Forward could open a
deleted Quest node's graph, and Refresh Nodes did nothing on questline nodes.
The gap: the questline editor lacked many of the node commands Blueprint users
reach for without thinking. Thank you to **DeadMorose777**, who opened both
pull requests, for finding all five. Alignment, Select All, F2 rename, Go To
Definition, comment entries, and Refresh Nodes now all work in questline
graphs.

Working on those turned up more problems of the same kind, and this release
fixes them too. The node placement hotkeys gain A, S, and D for AND, OR, and
NOT, count only when pressed on their own, and open a new node's title for
renaming. Pressing Q and clicking right away now places a Quest; before, Q
had to be held for about half a second first. Undo now keeps the questline Rewards panel up to date. When importing from
JSON, the Data Resolver no longer drops a tag the project doesn't register,
and an import now says when it skips a value it can't read. The README is
now a short introduction, with the full reference moved to pages under
`Docs/`.

A Step's prerequisites now hold back its completion under either Gate
setting, and a Blocked Step now refuses all progress, its completion
included. Before, both refused only Trigger component fires, so an objective
that takes its own input, such as a signal, a fact, or a timer, ignored them.
Request Progress, new for such objectives, has the Step count or refuse each
unit of that input like a Trigger component's fire. A Step a Giver offered
now keeps to its Gate setting after the give, too. And a Blocked quest no
longer looks ready to give: ENABLED now waits for the block to clear as well
as the prerequisites.
A new event, PREREQUISITE STATUS FLIPPED, says when a quest's prerequisites
become met or stop being met, whether it is waiting for a Giver or, for a
Step, already running.

Resolve Quest on an active quest now runs the graph, as if the quest had
finished on its own. On a quest nothing has activated yet, it stores the
outcome until something does, and saves keep it. And ending a quest from
inside one of its own events now really ends it: nothing more starts in it,
and the rewards it earned are still paid.

Blocking a Quest now blocks everything inside it, and unblocking it clears
everything inside. A Blocked Quest doesn't complete until the block is
cleared.

You can now save from inside any quest event. Before, a save made on COMPLETED,
the natural place for an autosave, loaded with the Step finished and nothing
after it started.

The Observe Quest Lifecycle Blueprint node hears events again. None of its
event pins had fired since 0.8.1.

### Added

- **The questline editor has the Blueprint editor's node layout commands.**
  Right-click a node for Organization › Alignment, which lines up, spaces
  out, or stacks the selected nodes: Align Top, Middle, Bottom, Left, Center,
  and Right, Straighten Connection(s), Distribute Horizontally and
  Vertically, and Stack Horizontally and Vertically. Each is one undo step.
  The align shortcuts work too: Shift+W, Shift+S, Shift+A, and Shift+D align
  top, bottom, left, and right, and Alt+Shift+W and Alt+Shift+S align middle
  and center.

- **Ctrl+A selects every node, and F2 renames the selected one.** Ctrl+A
  selects every node in the graph on screen; inside a Quest node's graph,
  that is only that graph's nodes. F2 opens the title of the selected node
  for renaming, on any node with an editable title, such as a Quest, Step,
  Linked Questline, or comment. If the whole node is in view, the title opens
  where it is. If any part of it is off screen, the view first centers on the
  node and returns to 1:1 zoom.

- **Go To Definition opens what a node stands for.** Alt+G, or Goto
  Definition on a node's right-click menu, opens a Quest node's graph or a
  Linked Questline node's questline, the same as double-clicking the node.
  Double-clicking a Linked Questline node now opens the questline it links to
  in its own editor tab; it used to do nothing. Nodes with nothing to open
  don't show the entry.

- **Comment entries on the node right-click menu.** With several nodes
  selected, right-click one of them for Create Comment from Selection, which
  wraps them in a comment. With one node selected, the menu has a Node
  Comment box: type a note and press Enter, and it shows in a bubble above
  the node. Both are one undo step.

- **Refresh Nodes rebuilds a node's pins from its settings.** Right-click a
  node, or several selected nodes, for Refresh Nodes. Each node's pins are
  rebuilt to match its current settings, and a Linked Questline node's to
  match the questline it links to, so an outcome added or removed there
  shows up without compiling first. A pin the node no longer needs is
  removed if nothing is wired to it. If something is, the pin stays, marked
  stale, with its wires, so no wire disappears without you seeing it; Remove
  Stale Pins clears those. Blueprint's Refresh Nodes drops such a pin and its
  wires. The refresh is one undo step.

- **Delete, Cut, Copy, Duplicate, and Break Node Links are on the node
  right-click menu.** They sit under Node Actions with Refresh Nodes and
  Goto Definition, as on a Blueprint node. Delete, Cut, Copy, and Duplicate
  already worked from the keyboard.

- **A, S, and D place AND, OR, and NOT nodes.** Hold the key and click the
  graph, as with Q, W, E, R, and X. Press it while dragging a wire from a pin
  and the node arrives already wired: drag from a Step's Prerequisites pin and
  press A for an AND feeding it. Like the other placement keys, they count
  only when pressed on their own. Shift+A, S, and D still align, Ctrl+A
  selects all, Ctrl+S saves, and Ctrl+D duplicates, and a click with Shift,
  Ctrl, or Alt held never places a node, even while a placement key is held.

- **Observers can wait for the world state to be filled before they catch
  up.** C++ code that fills the World State subsystem after play begins, such
  as a save loaded in the background or facts sent from a server, can call
  `AddReadinessHold` first and `ReleaseReadinessHold` when it's done. Until
  the last hold is released, the Simple Core Observer, Quest Observer, Quest
  Trigger, Quest Giver, and Quest Reward Recipient components and the Observe
  Quest Lifecycle node wait to register. Then they catch up against the full
  set of facts instead of an empty one. `CallWhenStateReady` lets your own
  code wait the same way. Nothing takes a hold on its own, so a game that
  doesn't call these registers exactly as before.

- **An event for prerequisites becoming met, or no longer met.** PREREQUISITE
  STATUS FLIPPED is published when a quest's prerequisites, taken as a whole,
  become met or stop being met. It covers a quest that is waiting for its
  Giver, and a running Step until the Step ends. Before, only an offered quest
  announced such a change, through ENABLED and DISABLED. For a running Step, a
  lever that lights up while it can be used had nothing to listen for. Turn on
  On Prerequisite Status Flipped on the Observe Quest Lifecycle node, or
  Observe Prerequisite Status Flipped on a tag in the Quest Observer
  component; both are off by default. In C++, subscribe to
  `FQuestPrereqStatusFlippedEvent`. Prereq Status says which way it went and
  where each prerequisite stands. ACTIVATED carries the answer to start from.
  The event itself is not replayed to an actor that arrives late, but the
  ACTIVATED it receives carries the current answer.

- **Request Progress, for objectives that take their own input.** An
  objective that counts something other than Trigger component fires, such as
  a signal, a World State fact, or a timer, can now send each unit through
  Request Progress. The Step answers by the same rules as a fire: it refuses
  the unit while it is Blocked and, under Gate Progression, while its
  prerequisites are unmet. If the unit passes, Try Complete Objective runs and
  counts it, so one override handles both kinds of input. If not, nothing is
  counted, Progress Refused says why, and the node returns false. Add Progress
  on a counting objective now asks the same question before it counts. A C++
  objective that keeps its own count can ask with `PassesProgressGate`.

- **SimpleCore: Clear All Facts, and saving facts from Blueprint.** Clear All
  Facts removes every World State fact in one call. Get All Facts and Restore
  Facts copy the facts out and put them back, and Add Readiness Hold, Release
  Readiness Hold, and Is State Ready are nodes too. All of these took C++
  before. While a hold is in place, an event bound with Subscribe To Fact
  Added or Subscribe To Fact Removed waits for the release, as Observer
  components do. In a SimpleQuest project, start a new game with Reset Quest State
  instead of Clear All Facts: it clears the facts and ends every questline's
  run as well.

- **A quest manager subclass can describe a questline without running it.**
  `DescribeQuestlineGraph`, a new protected call on `UQuestManagerSubsystem`,
  fills in what the Quest State subsystem's queries and catch-up read about a
  questline: each quest's tag, its display data, and its place in the order.
  It starts nothing. No node is registered and no prerequisite is watched, so
  the questline can't run in that game instance. It is for a game that shows
  quests that run somewhere else. `GetRootQuestlineAssets` lists the compiled
  questlines that no other questline places, which are the ones to describe.
  It returns nothing until the asset registry has finished scanning. Both are
  C++ only.

- **SimpleCore: a tool can hear every publish and every fact write.** Two
  delegates for a tool that records or passes on what happens, such as a log,
  a replay, or a network mirror. `OnMessagePublished` on `USignalSubsystem`
  is called once for every publish, before its subscribers, with the channels
  it went out on. `OnFactWritten` on `UWorldStateSubsystem` is called for
  every change to a fact's count as it is made, with the new count and
  whether the store publishes a fact event for it. It is called right away
  even when several changes are grouped so that their events go out together,
  so it hears the writes in the order they were made. Restore Facts reports
  each count it changed. Gameplay code subscribes to a channel or a fact
  instead. Both are C++ only.

- **A Mapping can say which Quest each row is inside.** Set Nesting Column on
  a Mapping asset to one of your columns. Each cell holds the key of the
  Quest's row that the node sits inside, or `root` for the top level. An
  import places each node from it, a re-import moves a node whose cell
  changed, and an export fills the column in for every row. A blank cell
  leaves a node where it is, and puts a new one at the top level. A source or
  a Data Table row struct that lacks the named column is refused. Before, a
  source could only say where a node sits in a column named `graph`.

- **SimpleCore: one object can listen for many things.** A new form of
  `SubscribeMessage` takes one more value and hands it back to the handler as
  a third argument on every call. It is for an object that listens on behalf
  of things it keeps as data, such as rows in a table: subscribe once per row
  with the row's key, and each call says which row it is for. Each bound value
  is its own handler, so a publish calls the function once for each value it
  reaches. A function subscribed without one is still called once per publish,
  however many of its subscriptions the publish reaches. The value can be a
  pointer, an integer, an enum, an `FGuid`, an `FName`, or an `FGameplayTag`,
  and anything else fails to compile. `SubscribeToFactAdded` and
  `SubscribeToFactRemoved` have the same form, and each bound value is caught
  up on its own on the facts that are already true. `SubscribeRawMessage` has
  no such form. C++ only.

### Changed

- **A reward is granted from a copy.** Each grant runs on a copy of the
  reward and its modifiers that the game makes for that one grant. The copy
  starts from the values set on the questline and is let go when the grant
  ends. What this changes for a reward class of your own:
  - A variable written in Try Grant Reward is gone at the next grant. Keep a
    count that must last in a fact, or gate with Require Completion Count.
  - Every Deliver Reward call has to happen before Try Grant Reward returns.
    One made later, after a Delay for example, delivers nothing.
  - A C++ reward's settings must be `UPROPERTY` members. Only those are
    copied.
  - The reward has a world while it grants, so Try Grant Reward can use
    nodes and calls that need one. Describe Reward still runs on the reward
    as authored, which has none: reach the game there through the Viewer.

- **Saving no longer releases holds.** *Capture Quest State* used to release
  every hold first, so an autosave during a cutscene let the next quest start.
  The game you are playing now keeps its holds. They still aren't saved: in the
  game you load, whatever they delayed goes ahead.

- **All the facts of one quest change are written before anything hears about
  any of them.** A handler on a quest's Completed fact no longer finds its Live
  fact still there. If you use *On Any Fact Changed*, it fires once for the
  whole change.

- **DEACTIVATED reaches every listener before anything it leads to starts.**
  Quests wired to a Deactivated output used to start while some listeners had
  yet to hear it.

- **A refused activation is in the quest's history before ACTIVATION FAILED
  goes out.** A handler that read the history used to find the refusal missing.

- **C++ utility nodes can have their work saved too.** A node that overrides
  `ActivateInternal` works as before. One that calls `WorkThenForward` instead
  carries on after a load if the game was saved partway through its work.

- **`UQuestRewardNode::GrantRewardSet` is gone.** The quest manager grants
  rewards now, so that a save can fall between two of them. **This is a
  breaking change if your C++ calls it:** `TakeGrants` returns what one reward
  grants, with its modifiers applied, and leaves publishing to you.

- **Add Comment wraps the selected nodes.** Add Comment on the graph's
  right-click menu now puts the comment around the selected nodes, as the C
  key does. Only with nothing selected does it place the comment where you
  clicked. It used to place an empty comment at the click either way.

- **Pasted and duplicated nodes have their pins refreshed.** Each pasted
  node gets the same pin refresh as Refresh Nodes. A stale pin whose wires
  didn't come along with the copy is left behind.

- **A node placed with a hotkey lands with its first input pin under the
  cursor.** It used to land at an estimate that only suited nodes with a
  title bar. Now the node settles with that pin exactly under the cursor, as
  it already did when placed while dragging a wire. A knot is still centered
  on the cursor.

- **The Source Data button shows and hides the panel.** It is highlighted
  while the panel is showing, and a click closes it. If the panel is open
  but behind another tab, a click brings it to the front instead. Closing it
  keeps the chosen folder or Data Table and the last plan for when it
  reopens.

- **A re-import removes a wire only when the source could have kept it.** A
  wiring column speaks for its own pin on each row, so clearing a cell
  removes that wire. A table of connections speaks for every wire that leaves
  a node the source has a row for. Every other wire stays, and the plan
  counts those as left alone: in its summary, in the Source Data panel, and
  as `edgesLeftAlone` in the QuestPlanScan JSON. Before, a re-import planned
  to remove every wire the source didn't restate (see Fixes). One case
  changes for SimpleQuest's own tables: a node whose row was deleted, and
  which the re-import isn't set to remove, now keeps its outgoing wires. A
  format provider of your own whose files list connections sets
  `bHasEdgeTable` on the bundle in `ReadBundle`; the Data Resolver page says
  when that matters.

- **A re-import plan that finds nothing to change says so.** Planning a
  re-import onto an existing questline from the console, with
  `SimpleQuest.ImportQuestline --in-place` and no `--apply`, now ends with
  "the asset already matches the source - a re-import would change
  nothing." when there is nothing to do. Before, only the zero counts in the
  plan's summary line said so. Applying already printed its own version of
  the line.

- **An import warns about what it skips and about unregistered tags it
  keeps.** Creating a questline from a source, and planning a re-import onto
  one, now warn about any value that doesn't fit its field, such as the text
  `abc` in a number field, naming the row, the column, the value, and the
  type the field expected. They also warn about each tag the project doesn't
  register, which the import now keeps (see Fixes). The warnings count in the
  import's summary. Before, creating a questline skipped such a value without
  a word, and a re-import plan showed it as no change.

- **A Step never completes while its prerequisites are unmet, under either
  Gate setting.** Gate Completion already worked this way. Gate Progression,
  the default, refused Trigger component fires while the prerequisites were
  unmet but let everything else through, so an objective that completes on
  its own input, such as a signal, a World State fact, or a timer, completed
  and moved the questline on regardless. Now its completion waits, and goes
  through the moment the prerequisites hold. Gate Progression is now Gate
  Completion plus refused input: Trigger component fires, and whatever the
  objective sends through Request Progress. The setting's tooltips say so.

- **A Step a Giver offered keeps checking its prerequisites after the
  give.** The give checks them once, and until now that was the only check:
  once the Step was running, Gate Progression stopped refusing its Trigger
  component fires and Gate Completion stopped holding back its completion,
  even if the prerequisites stopped holding. A given Step now follows its Gate
  setting like any other, so a refused fire publishes Progress Refused. Before,
  the same Step was checked after a save was loaded but not before it, because
  whether it had waited for a Giver isn't saved.

- **A Blocked Step makes no progress, and can't complete.** Block already
  refused a running Step's Trigger component fires, but an objective that
  takes its own input kept counting, publishing PROGRESS, and completing. Now
  a Blocked Step refuses all of it: input to a counting objective, changes to
  its count, progress reports, and the completion. Each refusal publishes
  Progress Refused with Blocked as the reason. Clearing the block replays
  nothing. After a refused completion the objective keeps running, and it
  completes the next time it tries once the block is cleared. An objective
  whose input comes only once, such as a one-shot timer, has to try again
  itself. A completion that was already waiting on prerequisites when the
  block landed isn't lost; it waits for both, and subscribers hear UNBLOCKED
  before COMPLETED. Add Progress returns true only if the completion was
  accepted. Also Deactivate Targets on Set Blocked still ends a running target
  outright. Its tooltip, and the descriptions of Set Blocked and of a block
  request, said a running target continued to its current resolution; they now
  say its progress is refused until the block clears.

- **A Blocked quest no longer looks ready to give.** A Giver still offers a
  Blocked quest, and the give is still refused. But ENABLED, the event that
  says a give would succeed now, looked only at prerequisites, so it was
  published even while the quest was Blocked. Now it waits for the block to
  clear too. Blocking a quest that is already Enabled publishes BLOCKED, then
  DISABLED; clearing the block publishes UNBLOCKED, then ENABLED if the
  prerequisites are met. The Giver component's Enabled set, its On Give
  Availability Changed event, and Get Quest Phase follow the same rule, and
  C++ can ask it directly with `FQuestLifecycleQuery::IsEnabled`. Clearing a
  block never replays a refused give; the player gives again.

- **Blocking a Quest or a Linked Questline now blocks everything inside it.**
  A block used to lock only the Quest itself: it couldn't start again, but
  whatever was running inside went on. Now every Step and Quest in it is
  Blocked too, at any depth, and each publishes its own BLOCKED. Clearing the
  block clears everything inside, even a Step you had Blocked on its own. To
  lock a Step in a way that survives that, give it a prerequisite. To reach
  only the Quest you name, turn off the new Block Inner Graphs on Set Blocked
  and Set Quest Blocked, or Unblock Inner Graphs on Clear Blocked and Clear
  Quest Blocked. Both are on by default, in questlines you've already compiled
  too. **This is a breaking change if you blocked a Quest and relied on what
  is inside carrying on:** turn off Block Inner Graphs. That includes a Set
  Blocked node inside the Quest it blocks, which now also blocks whatever
  follows it.

- **A Blocked Quest or questline no longer completes.** When something inside
  reached its exit, it completed and started what comes next, block or not.
  Now the completion waits, and goes through when the block is cleared. Saves
  keep it. Deactivating the Quest or ending its questline's run drops it.

- **A linked questline's own tag now works for blocking and deactivating.**
  Set Quest Blocked, Clear Quest Blocked, Deactivate Quest, and the matching
  graph nodes take it to mean the Linked Questline node that places it, as
  Resolve Quest does. Before, they had no effect on a placed questline. If
  several nodes place it, the call logs a Warning and does nothing.

- **Resolve Quest on an active quest now runs the graph.** It used to record
  the outcome and publish COMPLETED, and nothing wired to that outcome
  happened. Now a quest that is running, or offered by a Giver, completes as
  if it had finished on its own: its rewards are granted and what comes next
  starts. A running Step's objective ends as Interrupted. A Quest first ends
  everything still active inside it. Each of those publishes DEACTIVATED, but
  nothing wired to their Deactivated outputs happens. If a Step's
  prerequisites are unmet, or those of a Quest still waiting for its Giver,
  the completion waits until they are met. A Blocked quest refuses and logs a
  Warning, and a running Step also publishes Progress Refused. A hold on the
  quest delays what comes next until it is released. Whatever a hold was
  keeping back inside a resolved Quest is dropped, and releasing that hold
  later does nothing. A linked questline's own tag now stands for the Linked
  Questline node that places it, unless the questline is running on its own;
  if several nodes place it, the call logs a Warning and does nothing. **This
  is a breaking change if you counted on Resolve Quest leaving the graph where
  it was.**

- **Resolve Quest on a quest nothing has activated yet now stores the
  outcome.** It used to record the outcome and publish COMPLETED right away,
  and nothing wired to that outcome happened. Now the outcome waits until
  something activates the quest. The quest then publishes ACTIVATED and
  COMPLETED without ever starting, its rewards are granted, and what comes
  next starts. A Giver doesn't have to give it first. Unmet prerequisites
  still make it wait, a Blocked quest still can't complete, and a hold still
  delays what comes next. The outcome is used once, and calling Resolve Quest
  again before then replaces it. Saves keep it. End Questline Run and Reset
  Quest State drop it, but Deactivate Quest doesn't. **This is a breaking
  change if you resolved a quest before it was active and relied on the
  result at once:** check Force Forward Activation to complete it right away.

- **Resolve Quest's Override Existing is now Force Forward Activation.** It is
  still off by default, and still lets a finished quest complete again, which
  now also grants its rewards and starts what comes next. On an active quest,
  it completes without waiting for prerequisites, and what comes next starts
  at once, even if a hold is on that quest. The hold stays on and still delays
  everything else. On a quest nothing has activated yet, it activates and
  completes the quest right away. If no loaded questline has the quest's tag,
  it records the outcome and publishes COMPLETED, and nothing starts. It
  doesn't get past a block. **This is a breaking change if you used Override
  Existing:** set the new pin instead. In C++, `bOverrideExisting` on
  `FQuestResolveRequestEvent` is now `bForceForwardActivation`.

- **`ChainToNextNodes` has a new last parameter.** It is an
  `EQuestResolutionSource`, and says whether the graph or an outside call
  completed the quest. **This is a breaking change if your C++ quest manager
  overrides it:** add the parameter to your override and pass it on to
  `Super`.

- **Signal routing has two choices now, Exact Match and Descendants.**
  Ancestors and Bidirectional are gone. They were never finished: Ancestors
  acted like Exact Match, and Bidirectional like Descendants. Saved Blueprints
  that used them switch to the one they already acted like. **This is a
  breaking change if your C++ names `ESignalRoutingMode::Ancestors`,
  `ESignalRoutingMode::Bidirectional`, `IncludesAncestors`, or
  `ESignalSubscriberRouting`,** an enum nothing used, which is gone as well.

- **Up to eight Facts Panels can be open at once.** There was no limit before.
  Opening one more brings the first panel forward.

- **SimpleCore's Subscribe To Fact Added and Subscribe To Fact Removed hand
  your event the fact's tag.** Subscribe To Fact Added's event also gets Catch
  Up. Before, both handed over a payload to unpack with Get Instanced Struct
  Value. **This is a breaking change for a Blueprint that binds an event to
  either node:** change the event's inputs to Fact Tag, plus Catch Up for
  Subscribe To Fact Added. In C++, `SubscribeToFactAddedDynamic` takes the new
  `FOnWorldStateFactAdded`. Nothing in SimpleQuest's content used either
  node.

- **Quest node classes are no longer offered to Blueprint.** *Quest*, *Quest
  Step*, and the other classes the questline compiler makes could be picked
  as a Blueprint's parent class, as a variable type, and as a cast target. A
  Blueprint child of one was never used, because the compiler makes every
  node itself. To change what a Step does, write an objective.

- **A C++ node's functions have a new first parameter.** It is an
  `FQuestNodeCall`, and it says which game the node is working for: ask it
  for the world, the quest manager, and the other subsystems. Every game in
  the process that runs a questline shares its compiled nodes, so a node is
  told on each call. **This is a breaking change if you wrote a C++ node:**
  add the parameter to your overrides of `Activate`, `ActivateInternal`,
  `DeactivateInternal`, `ForwardActivation`, `DoWork`, `EndRun`,
  `OnRegisteredWithManager`, and `OnQuestStateReplaced`, and pass it on to
  `Super`, `WorkThenForward`, and `ForwardActivation`.

- **Nine delegates are removed from the quest node classes.** They are
  `OnNodeStarted`, `OnNodeCompleted`, `OnNodeActivationRefused`, and
  `OnNodeForwardActivated` on `UQuestNodeBase`, and `OnNodeProgress`,
  `OnNodeRefused`, `OnNodeProgressRequested`, `OnNodeTriggerDeactivation`,
  and `OnNodeTriggerSatisfied` on `UQuestStep`. The quest manager bound them
  when it loaded a questline, and nothing else in the plugin used them.
  **This is a breaking change only if your own C++ bound one of them.**

- **An objective's five report delegates are C++ delegates now.**
  `OnQuestObjectiveComplete`, `OnQuestObjectiveProgress`,
  `OnQuestObjectiveRefused`, `OnQuestObjectiveTriggerDeactivation`, and
  `OnQuestObjectiveTriggerSatisfied` on `UQuestObjective` were dynamic
  delegates that only the Step bound. The quest manager binds them now, and a
  dynamic delegate can't carry which Step a report is for. Bind one with
  `AddUObject` or `AddWeakLambda` where you used `AddDynamic`. Blueprint never
  saw them. `UQuestStateSubsystem::PublishEntryRecorded` also takes one more
  argument, the event that entered the quest. **This is a breaking change only
  if your own C++ bound one of the five or called that function.**

- **`UQuestNodeBase::IsGiverGated` is removed.** Whether a quest was offered
  by a giver is something one game knows about it, so it is no longer on the
  node, which every game shares. Nothing in Blueprint used it. From Blueprint
  or C++, `Is Quest Pending Giver` says whether a quest is waiting for its
  giver now, and On Started carries the giver's actor when a give started the
  quest. **This is a breaking change only for your own C++ that called it on a
  node.**

- **`UQuestNodeBase::Activate` takes one more argument, and
  `GetLastIncomingEventID` is removed.** `Activate` is told whether to skip
  the node's prerequisites, where the quest manager used to set a flag on the
  node before it called. The completion that last reached a node is no longer
  on the node, which every game shares: each game keeps it. **This is a
  breaking change only for your own C++ node that overrides `Activate`, which
  needs the new `bool bBypassPrerequisites` parameter, or that called
  `GetLastIncomingEventID`.**

- **Every function a game calls on a quest node is `const`.** A compiled node
  is one object that every game in the process shares, and what each game
  knows about a node is kept by that game's quest manager. The node classes
  now say so: `Activate`, `ActivateInternal`, `DeactivateInternal`,
  `ForwardActivation`, `WorkThenForward`, `DoWork`, `EndRun`,
  `OnRegisteredWithManager`, and `OnQuestStateReplaced` are `const`, and the
  quest manager holds the nodes it registered as `const`. Breaking for a C++
  node class of your own: add `const` to each of these that you override.
  An override that writes one of the node's own members no longer compiles.
  Keep what the node needs for one game where that game owns it, such as a
  fact in World State. `UQuestRewardNode::ResolveAdvertisedFromManifest`
  is a template now and takes either map of nodes, a questline asset's or
  the quest manager's.

- **A quest node no longer holds what it was activated with, and
  `ResetTransientState` is removed.** The protected members
  `UQuestNodeBase::PendingActivationContext` and `ActingSince` are gone. A
  compiled node is shared by every game that runs its questline, so what one
  game activated it with is kept by that game. A node class of your own
  reads them with `GetPendingActivationContext(Call)` and
  `GetActingSince(Call)`, passing the call it was handed.
  `UQuestNodeBase::ResetTransientState` is removed, because a node has
  nothing left to reset between sessions. **This is a breaking change only
  for your own C++ node classes that read either member or overrode
  `ResetTransientState`.**

- **A Step no longer holds its objective, and five getters on `UQuestStep` are
  removed.** `GetLiveObjective`, `GetReceivedRuntimeContext`,
  `GetCompletionContext`, `GetCompletionForwardParams`, and
  `GetTimesInterrupted` are gone, and so are the public fields
  `ReceivedRuntimeContext` and `CompletionForwardParams`. A compiled Step is
  shared by every game that runs its questline, so what one game's run of it
  holds is kept by that game. To get the objective a Step is running, call
  `UQuestStateSubsystem::GetActiveObjectiveForTag`. To get what it was
  started with, call `GetLastActivationParamsSnapshot` on the same subsystem.
  An objective's outer is now its game's quest manager, where it used to be
  the Step. **This is a breaking change only for your own C++ that called one
  of these on a Step, or that reached a Step through an objective's outer.**

- **A quest node no longer has a world.** `UQuestNodeBase::GetWorld` returned
  the world of the game that loaded the questline last, which was the wrong
  one whenever two games shared the questline. A compiled node is shared by
  every game that runs it, so it now keeps no game: `GetWorld` on a node
  returns null, and `RegisterWithGameInstance` is gone. A node function that
  needs the game takes it from the `FQuestNodeCall` it is handed. One thing
  leaned on the old behavior without meaning to: a reward placed on a Grant
  Rewards node could reach a world through its node, where a reward on a
  questline's outcome never could. Neither can now. Reach the game through the
  instigator in the reward's context, as the built-in modifiers do. An
  objective still has a world, and it is now the right one. **This is a
  breaking change only for your own C++ that called either function on a node,
  or a reward that used itself as its world context.**

- **Two C++ functions are removed.** `UQuestNodeBase::IsAwaitingPrerequisite`
  is gone, because a node no longer keeps what it is waiting on: the quest
  manager of each game does. The form of
  `FPrereqLeafSubscription::SubscribeLeavesForReevaluation` that heard a
  fact being added but not removed is gone too; use the form that hears
  both. Nothing else in the plugin called either. **This is a breaking
  change only if your own C++ called one of them.**

- **Deactivate Quest on a Quest follows the Quest's graph, and has an option
  that doesn't.** Deactivating a Quest or a questline used to mark it
  Deactivated and announce it whatever was still running inside, which left
  it Live and Deactivated at once, in the game and in every save made after.
  Now the deactivation goes to whatever the Quest's Deactivated output is
  wired to, on the Quest node and on the Start node inside it, and the Quest
  is deactivated only if nothing inside is still running or offered after
  that. If something is, the Quest stays as it was: no On Deactivated, no
  Deactivated fact, and one line in the log naming what kept it running.
  What its Deactivated output starts still starts. The new **Deactivate
  Inner Graphs** checkbox, on the *Deactivate Quest* node and the Blueprint
  call, is the way past the graph: everything inside the Quest is ended
  first, at any depth, then the Quest, and nothing wired to a Deactivated
  output happens for any of them. It is off by default. *Set Blocked* with
  *Also Deactivate Targets* reaches as far as its block does: with *Block
  Inner Graphs* on it ends everything inside, and with it off the Quest's
  graph decides. A Quest or questline that runs again after it was
  deactivated, because a Step inside it was started, also drops the
  Deactivated fact now. Steps are unchanged. **If you deactivate a Quest while
  Steps inside it are running and relied on the Quest's On Deactivated,**
  wire its Deactivated output to those Steps or check Deactivate Inner
  Graphs. See [Deactivating a
  quest](Docs/BuildingYourFirstProgression.md#deactivating-a-quest).

### Fixes

- **Messages about stale tags name the right menu.** Six log warnings and one
  validation message sent you to Window > Developer Tools > Debug for the
  Stale Quest Tags panel. That was the Unreal Engine 4 path. The panel is
  under Tools > Debug, and the messages say so now.

- **One compile is enough.** The first compile of a new questline left out
  everything that refers to one of its new gameplay tags. A prerequisite was
  never met, so the Step or Quest that waited on it never moved on. The
  questline itself never completed, so it never paid its rewards. Renaming a
  node did the same to the prerequisites that wait on it. Compiling a second
  time fixed it, but nothing told you to. **If you saved a questline after only
  one compile, compile it and save it again.**

- **Start pins in a linked questline fire.** Two kinds of Start pin did nothing
  there: a pin inside a Quest, named after another node in that questline, and
  a pin on the linked questline's own Start node, when the questline that links
  it was linked too. Whatever they led to never started, and nothing told you.
  **Recompile any questline that contains a Linked Questline.**

- **A Start node's pins work as prerequisites.** You could wire a pin such as
  "Reached (Clear the Gate)" into a node's Prerequisites, but the compiler
  skipped it with a warning, so the node wasn't gated at all. Now the
  prerequisite is met once the pin has fired. If the Quest has Resettable Replay
  on, starting it over makes the prerequisite wait for the pin again.

- **A Quest that waits for Entered starts.** If you wired a Start node's Entered
  pin into the Prerequisites of a Quest inside, and nothing else in there could
  start first, that Quest never started. It was waiting for the Quest around it
  to be Live, and a Quest isn't Live until something inside it is. Now Entered
  works like the other Start pins: the prerequisite is met once the pin has
  fired. That also means a prerequisite rule built on Entered stays met after
  the Quest ends, where before it stopped being met. **Recompile any questline
  that uses Entered as a prerequisite.**

- **Refresh from Sources keeps your wires.** A Start node's pins are named after
  the nodes that lead into the Quest, so a pin's name can change. That happened
  when you renamed a source, when a second source with the same outcome came or
  went, or when you ticked or cleared a source's checkbox. Each time, you got a
  new pin with no wire, and the wire stayed on a stale one. Now the pin is
  renamed and keeps its wire.

- **The compiler warns when a Start node is out of date.** If you wired a Quest
  or a Linked Questline to a different source and didn't click Refresh from
  Sources on the Start node inside, its pins went on waiting for the old source.
  Nothing started, and nothing told you why. Now a warning names the pin and the
  source.

- **Refresh from Sources finds a Linked Questline node inside a Quest.** Before,
  it only looked at the top level of each questline, so the sources of a node
  inside a Quest were missing from the linked questline's Start node.

- **Quests copied together with the node that starts them work.** If you copied
  a Quest along with the Step that leads into it and pasted both, the pasted
  Quest still waited for the original Step, so it never started. The compiler
  didn't warn you. Now the pasted Quest starts from the pasted Step. The same
  goes for a Quest inside a Quest you copy, and for a questline you duplicate in
  the Content Browser. A Quest you copy without its source keeps the original
  source. Copies you've already made aren't changed. To fix one, open the copied
  Quest, select its Start node, and click Refresh from Sources. If that leaves a
  stale pin with a wire, move the wire to the new pin.
  - Thanks to **DeadMorose777**, who reported this in
    [issue #33](https://github.com/TheGeebus/SimpleQuest/issues/33).

- **A Giver keeps offering a quest while any copy of it is on offer.** When a
  questline is placed more than once, the copies of a quest inside it share a
  tag. As soon as one copy started, ended, or was Blocked, a Quest Giver
  Component with that tag stopped listing it, even if another copy was still on
  offer. Give All Quests then skipped it, Can Give Any Quests could say no, and
  On Give Availability Changed reported it gone. The Giver now drops a quest
  only when no copy is left to give.

- **One copy completing no longer changes what another copy's tag says.** With
  two copies of a quest, the tag they share could stop reading as Live, or as
  waiting for a giver, when one copy completed and the other was still running
  or on offer.

- **Changing a Giver's or a Trigger's list while it is in use no longer
  crashes.** Give All Quests could crash if an On Quest Given handler removed
  the quest from the Giver. Remove Tags From Give and Remove Tags From Trigger
  could crash when you passed them the component's own list.

- **A Giver with both a Quest and a Step inside it tells them apart.** When only
  the Step was on offer, Is Quest Activated and Is Quest Enabled said yes for
  the Quest too, and Give All Quests tried to give it.

- **A give starts only the quests that are on offer.** When a questline is
  placed more than once, the copies of a quest inside it share a tag, and a
  give that named that tag started all of them, even ones the player hadn't
  reached yet. If one copy was already running, the give was refused instead.
  A give now starts each copy that is on offer and ready, and leaves the others
  alone.
  - Thanks to **DeadMorose777**, who reported this in
    [issue #50](https://github.com/TheGeebus/SimpleQuest/issues/50).

- **A replayed questline no longer remembers its last run.** With Resettable
  Replay on, each quest inside it was reset only when the new run got there.
  Until then, its last result could still meet a prerequisite, and a quest that
  had been deactivated still counted as deactivated. Everything inside that has
  Resettable Replay on is now reset as the questline starts, also when you
  replay it after a load. A Quest that was deactivated partway and then started
  again is reset the same way.

- **Observe Quest Lifecycle hears events again.** Since 0.8.1, the Blueprint
  node never told the game which of its events were ticked, so none of its
  event pins fired. The only signs were a warning in the log when the Blueprint
  compiled, and another in play saying the quest "has no exposed events". Nodes
  you've already placed work again without being replaced. The components that
  listen for quest events weren't affected.

- **A game saved from inside a quest event carries on where it was.** Events go
  out while a quest is still completing or starting, and a save made in that
  moment lost the rest: the next quests, rewards still to be granted, and facts
  still to be added. A save on the last PROGRESS loaded with a full count and a
  Step that never completed. A save on ACTIVATED or STARTED loaded an Objective
  that was told it had been restored, when it had never been set up. All of it
  now carries on after the load. Saves you already have still load.

- **A Quest waiting on prerequisites remembers every way it was reached.** Two
  quests could lead to different parts of a waiting Quest, and after a load
  neither part started.
  - Thanks to **DeadMorose777**, who reported this in
    [issue #52](https://github.com/TheGeebus/SimpleQuest/issues/52).

- **Saving before a load has finished no longer loses progress.** What the load
  still had to restore now goes into the new save.
  - Thanks to **DeadMorose777**, who reported this in
    [issue #53](https://github.com/TheGeebus/SimpleQuest/issues/53).

- **Questline rewards that hold only Reward Sets are now checked when the
  questline compiles.** Questline-level rewards keyed on an outcome that none
  of the questline's Exits produce are refused at compile, but the check
  skipped any entry with no rewards of its own. An entry holding only Reward
  Sets could sit on a stale outcome, compile cleanly, and never grant. Rewards
  keyed on a current outcome were always granted.

- **A Linked Questline node now lists the Reward Sets the linked questline
  grants.** Its Grants list skipped entries that held only sets, so a
  questline rewarded entirely through sets showed no Grants list at all. Each
  set is listed by asset name, ahead of the inline reward types, in the order
  they are granted.

- **The questline Rewards panel's stale-outcome warning updates as you
  edit.** The warning was worked out once, when the panel was built, so
  changing an Exit's outcome with the picker on the node, undoing, or deleting
  an Exit left it out of date until you clicked away and back. It now follows
  the graph as it changes.

- **Undo and redo now update the questline Rewards panel.** Undoing or
  redoing an added or removed reward outcome, or a change to an entry's
  outcome, changed the questline but left the panel showing the old rows
  until you clicked away and back. A row left over from an undone outcome
  change also had buttons that did nothing. The panel now rebuilds after any
  undo or redo that changes the questline's rewards.

- **The stale-outcome warning is also more accurate.** Its tooltip called
  every stale entry a compile error, but the compile skips empty entries. For
  an empty entry it now says the compile will fail once the entry holds a
  reward or a Reward Set. And an entry whose outcome was set to (none) is now
  flagged even while the questline has an Exit with no outcome chosen yet; the
  compile already refused one that held rewards.

- **Adding or removing a condition pin on an AND or OR node can now be
  undone.** Neither edit was recorded for undo, so Ctrl+Z skipped it and undid
  the edit before it instead. Each is now one undo step, whether it was made
  from the right-click menu or the node's + button. Undoing a removal brings
  the pin back and returns the wires on the pins after it, which the removal
  had renumbered, to where they were.

- **The AND and OR right-click menu shows one Prerequisite heading.** It
  showed two: one over Examine Prerequisite Expression, and a second over Add
  Condition Pin and Remove Condition Pin. All three entries are now under one
  heading.

- **Back and Forward in the questline editor no longer open a deleted Quest
  node's graph.** The history kept the graph inside a Quest node after the
  node was deleted, so Back or Forward could open a graph that was no longer
  part of the questline. Both now skip it, along with any graph nested inside
  it, and are greyed out when nothing is left to go to. Undoing the delete
  brings those graphs back within reach.

- **Undoing a Quest node's placement while inside it no longer crashes the
  editor.** Placing a Quest node, opening it, and pressing Ctrl+Z crashed the
  editor. The editor now steps back to the graph you were in before. Redo
  puts the node back, and Forward opens it again.

- **Nodes placed with a hotkey now open their title for renaming.** A Quest,
  Step, or Linked Questline node placed from the right-click menu opens its
  title with the name selected, ready to type over, but one placed with Q, W,
  or E didn't. It now does too, once you let go of the key, so a held key
  can't type its letter into the title. Knots and Exits have no title and are
  placed as before. To place several nodes in a row, press Enter or Escape
  between them; Escape keeps the default name.

- **Pressing Q and clicking right away places a Quest.** Q is also the
  graph's Straighten Connections key, and that command took the first press,
  so a Quest appeared only if Q was held until the key started repeating,
  about half a second. Q now does both: it
  straightens the wires between the selected nodes, and a click while it is
  held places a Quest. Typing in a text box, such as a title being renamed,
  never counts as holding a placement key.

- **Switching apps while holding a placement hotkey no longer leaves it
  held.** If you held a placement key, switched to another app, and let go
  there, the questline editor still treated the key as held when you came
  back, so a plain click on the graph placed a node. The key now counts as
  released as soon as the editor loses the keyboard to another app.

- **Re-importing from a Data Table leaves alone what the table doesn't
  show.** A Data Table holds what its row struct has fields for, and a
  questline can hold more: wires that no wiring column covers, nodes inside a
  Quest, and rewards. Planning a re-import from such a table listed each of
  those wires for removal and each of those nodes as a move to the top level.
  Those wires and nodes now stay as they are. Writing a questline to a Data
  Table still warns how many wires, nested nodes, and rewards the table has
  no place for. That warning said they "would be lost"; nothing was removed
  from the questline, so it now says they would not be written.
  - Thanks to **DeadMorose777**, who reported the lost wires in
    [issue #40](https://github.com/TheGeebus/SimpleQuest/issues/40) and the moved nodes in
    [issue #39](https://github.com/TheGeebus/SimpleQuest/issues/39).

- **A row nested inside itself is refused.** A row whose nesting leads back
  to itself, directly or through other rows, now stops the import with the
  row's name, and a re-import refuses to move a Quest into a Quest it already
  holds. Before, nothing checked for either.
  - Thanks to **DeadMorose777**, who reported this in
    [issue #39](https://github.com/TheGeebus/SimpleQuest/issues/39).

- **Re-import plans no longer warn about a `struct` column.** Since 0.8.0,
  planning an in-place re-import warned that column 'struct' matches no
  property and would be ignored, once for each questline-level reward entry
  and each reward holding structured settings, such as a Generic reward's
  amount. That column names the type of value a row holds, the way the
  `class` column names a node's class, so nothing was being ignored, and
  applying the re-import was never affected.

- **Importing from JSON keeps a tag the project doesn't register.** JSON,
  the default import format, writes a tag as its bare name, and the import
  dropped any name the project hadn't registered, in a single tag field and
  in a tag container alike, without a warning. A questline restored from a
  JSON export could lose a prerequisite's tag this way, and a re-import plan
  showed a change to such a tag as no change. The import now keeps the name,
  as opening a saved questline does, and warns that the tag isn't
  registered. TSV imports always kept it.

- **The Facts and Quest State panels show the server when PIE runs with
  clients.** With more than one player in Play In Editor, both panels
  watched the last instance the editor created, which is a client whenever
  one runs. They now watch the first instance that isn't a client: the
  listen or dedicated server, or the first standalone game. The PIE graph
  overlay reads the same source, so it follows the server too. The log line
  each panel writes at PIE start now names the world it chose and its net
  mode.

- **A Blueprint can subclass the Reward Recipient component to decide which
  grants it takes.** Does Reward Target Me is the check a Reward Recipient
  runs on every grant it hears. By default a broadcast grant is for every
  recipient subscribed to its reward type, and a targeted grant is for the
  actor it names and any actor that actor owns, such as a controller's pawn.
  The function was meant to be overridden, but the component couldn't be the
  parent of a Blueprint, so only C++ could change the answer. A Blueprint
  subclass now can. With Activation logging set to Verbose in Project
  Settings, a recipient that turns a grant down logs it, naming the class
  that decided.

- **A completion held back by its prerequisites now waits out a hold on the
  quest it depends on.** Say a Step on Gate Completion waits for another
  quest's outcome, and game code holds that quest with `Hold Quest
  Advancement`. When that quest finished, the waiting completion went through
  at once, hold or no hold. It now waits until the hold is released.
  Releasing the hold also lets a waiting completion go ahead. Before, one that
  was waiting only on the hold, because the quest had already finished,
  waited until something else woke it, or forever.

- **A waiting completion no longer goes through after its Step has
  ended.** When two Steps waited on the same prerequisite and the first to
  complete deactivated or resolved the second, the second could still
  complete in the same moment, with no outcome. It now stays ended.

- **A completion waiting on a NOT prerequisite goes ahead when the fact is
  removed.** Under NOT, removing the fact is what meets the prerequisite, but
  the waiting completion listened only for facts being added. It waited until
  some other prerequisite changed, or forever.

- **An offered quest remembers what it's waiting for after a load.** A save
  kept the offer, but not that its prerequisites were unmet. After loading,
  the quest looked ready, its Giver could give it early, and no ENABLED or
  DISABLED followed when its prerequisites changed. Loading now works out
  again what each offer is waiting for.

- **A completion waiting on prerequisites survives a save.** When a Step's
  objective finishes while its prerequisites are unmet, the completion waits
  for them. A save didn't keep that, so after loading, the player had to do
  the objective again. Now the completion is still waiting after a load.

- **Giving or blocking a quest from On Activated no longer sends a wrong
  ENABLED.** A quest given as soon as it was offered still published ENABLED,
  after its STARTED, and one blocked at that moment published ENABLED while
  Blocked. Now the first publishes none, and the second waits for the block to
  clear.

- **A Blocked quest can't restart through its Giver.** Activating a Blocked
  quest again was let through when it had a Giver and every Step it leads to
  was already running. It's now refused with Activation Failed, reason
  Blocked, as it already was without a Giver.

- **A Quest waiting on its prerequisites no longer starts while Blocked.** If
  they were met during the block, it started anyway. Now it starts once they
  are met and the block is cleared, whichever comes last.

- **Start Questline no longer starts a Blocked questline.** It's refused with
  Activation Failed, reason Blocked, as a Blocked Quest already was. Clearing
  the block doesn't start it; call Start Questline again.

- **An event could be lost when one function listened for two event types.**
  Two Subscribe Message Of Type nodes on the same tag, sharing one event, each
  asked for a different type. For quest events, only the type subscribed first
  ever arrived. The same could happen with one node on a tag and the other on
  its parent, and with `SubscribeRawMessage` in C++. A subscription that
  ignored an event for its type was counted as having received it. Now only a
  call to your function counts. An event two matching subscriptions both hear
  still arrives once.
  - Thanks to **DeadMorose777**, who reported this in
    [issue #44](https://github.com/TheGeebus/SimpleQuest/issues/44).

- **A function subscribed twice to the same tag is called once per event.** It
  was called twice when the event went out on a single tag.

- **Catching up on facts tells each handler about a fact once.** A Simple Core
  Observer watching both `Power` and `Power.On` was told twice that `Power.On`
  was already true, and so was an event bound to both with Subscribe To Fact
  Added. Subscribing again after unsubscribing still tells it afresh.

- **A handler that changes facts while catching up hears about it.** A fact it
  added under the tag it was subscribing to never reached it, and a fact it
  removed could still be reported as true. A Simple Core Observer also missed
  On Fact Removed for it.

- **A handler can stop watching a fact while it's being caught up.** A Simple
  Core Observer entry removed from inside its own catch-up went on watching. So
  did a later entry in the list, and an entry added again with new settings
  kept its old ones as well.

- **The same now goes for quest tags.** A Quest Observer entry that a handler
  removed, or added again, while an earlier one was catching up was registered
  anyway. An entry changed inside its own catch-up was told about some quests
  twice, and so was a tag added from On Fact Added while the component was
  still starting up. Register Quest Observer, called again from a Blueprint
  child, now replaces what it registered before.

- **An actor destroyed while one of its components catches up hears nothing
  more.** "If this quest is already finished, destroy me" destroyed the actor,
  but its Quest Observer went on to the next tag, and its Quest Trigger to the
  next Step. An actor destroyed from On Fact Added still had its Observer,
  Trigger, and Giver start listening for quests.

- **A handler that subscribes while an event is going out isn't called for that
  event.** It was, if it subscribed to a tag further up, and it could be told
  twice about the same fact.

- **SimpleCore can be packaged on its own.** Unreal's plugin packaging stopped
  on properties without a category and on two missing includes.

- **A SimpleCore node that can't reach a game says so.** Called from an
  object that isn't part of a running game, or in a game instance's Init
  event, a SimpleCore node did nothing and logged nothing. It now logs a
  Warning that names the node and the object. The two unsubscribe nodes stay
  quiet, because they run while things are being torn down, and so does every
  node in the editor outside play.

- **SimpleCore's Restore Facts keeps only facts.** A map entry with no tag,
  or with a count below one, went into the store as it was. Clear Fact and
  Clear All Facts then announced it as removed when it had never been true,
  and a negative count absorbed the Add Fact calls that followed. Those
  entries are now left out, and a Warning names them.

- **ACTIVATED no longer says a Step's prerequisites are met when they
  aren't.** A Step with no Giver starts whatever its prerequisites say, and
  they gate its progress or completion while it runs. But its ACTIVATED always
  reported them as met and listed none, so a listener that showed a Step as
  locked or ready showed it as ready. ACTIVATED now carries where each one
  stands, both as the Step starts and when it is replayed to an actor that
  arrives late.

- **A running Step's prerequisites can be read while it runs.** Get Quest
  Prereq Status answered only for a quest waiting for its Giver, and reported
  a running Step's prerequisites as met whatever they were. It now answers for
  both, also after a save is loaded. Query Quest Activation Blockers lists a
  running Step's unmet prerequisites beside Already Live, and the Prereq
  Status tab of the Quest State view lists running Steps that have
  prerequisites.

- **Interact All Targets could be left with no way to finish.** If the last
  target the player hadn't reached was destroyed, nothing was left that could
  complete the Step. Firing any target that already counted now completes it.

- **Ending a quest from inside one of its own events now really ends it.**
  Game code can resolve or deactivate a quest, or end its questline's run, as
  it hears that quest's ACTIVATED, STARTED, or COMPLETED. The call worked, but
  whatever was already under way then carried on. A Step deactivated from its
  own ACTIVATED still got an objective, and a Quest resolved as one of its
  Steps completed still started the next one. Now nothing more starts in a
  quest that has ended. What a finished Step's outcome leads to still happens
  if it isn't a Step or a Quest, so its rewards are paid. The start stays in
  the quest's history either way.

- **Starting a new game from inside a quest event leaves the old game
  behind.** Calling Reset Quest State, or loading a save, from a subscriber to
  a quest event cleared everything, and then whatever was under way wrote its
  facts and started its next Steps in the new game. Now nothing carries over.

- **Deactivating a Step that waits for its Giver ends it completely.** The
  Quest and questline around it stayed Live, though nothing in them was active
  any more. They no longer do.

- **Nodes that show tags no longer flicker when the graph changes.** Set
  Blocked, Clear Blocked, Deactivate Quest, Add Fact, Remove Fact, and Clear
  Fact were drawn for a frame without their tags after every change to the
  graph, then grew back to full size. They are now drawn at full size from
  the start.

- **Each docked Facts Panel remembers its own view after a restart.** Panels
  were numbered in the order they opened, so closing the first of two and
  restarting the editor made the other forget which view it was showing. Each
  panel now has its own place in the saved layout. If you already have several
  docked, close them and open them again once to get this.

- **A Giver already in the level lists what the loaded game offers.** A Quest
  Giver Component that was in the level when you called Restore Quest State or
  Reset Quest State kept the lists it had before. It went on offering a quest
  the loaded game doesn't offer, with Can Give Any Quests saying yes. It
  didn't list a quest the save has waiting for a Giver, so Give All Quests
  skipped it. A Giver that registered after the load was already right. Now a
  Giver drops what the new state doesn't offer as soon as the state is
  replaced, and lists a saved offer when that quest's questline is back and
  the quest can be given. On Give Availability Changed reports both with a new
  Reason, State Replaced. In C++, `OnQuestStateReplaced` and `OnOffersRestored`
  on `UQuestStateSubsystem` are called at those two moments, for anything else
  that keeps its own copy of quest state.
  - Thanks to **DeadMorose777**, who reported this in
    [pull request #54](https://github.com/TheGeebus/SimpleQuest/pull/54).

- **Closing a Facts Panel clears the settings of any view in it.** Before, only
  the settings of the two built-in views were cleared. A view added by another
  plugin is now covered if it saves its settings under the panel's key.

- **When two games in one process run the same questline, an activated Quest
  checks its own game's facts.** A server and a client in Play In Editor are
  two such games. They share the questline's compiled nodes, and each node
  remembered one game: the last to load the questline. So a Quest one game
  activated checked its prerequisites against the other game's facts. A node
  is now told which game is activating it.

- **When two games in one process run the same questline, a utility node
  works in its own game.** Add Fact and the other nodes that do something
  and then pass their activation on did it in the game that loaded the
  questline last, whichever game reached them. Each now does its work in the
  game that reached it, and what it leads to starts there too.

- **When two games in one process run the same questline, a Step starts in
  the game that activated it.** A node told the quest manager what happened
  to it through delegates the manager bound when it loaded the questline, so
  every report reached the game that loaded it last. A node now tells the
  quest manager of the game that called it. A Step's start, an activation
  its prerequisites refuse, and the registration of its objective each land
  in the game that asked.

- **When two games in one process run the same questline, whatever waits on
  a prerequisite wakes in its own game.** A Quest, a Step, or a Prerequisite
  Gate that waits on its prerequisites listened for them itself, in the game
  that loaded the questline last. It slept through its own game meeting
  them, and started in the other game when that game did. A Prerequisite
  Rule kept its fact by the last game's facts, and an Activation Group
  opened in the last game whichever game triggered it. Each game's quest
  manager now listens for its own nodes, so all three act in the game where
  the change happened. Two games that wait on the same Quest at the same
  time are still not kept apart; that part isn't fixed yet.

- **When two games in one process run the same questline, an objective reports
  to the game that started its Step.** A Step listened to its own objective
  and passed each report to the game that loaded the questline last. So an
  objective that completed, reported progress, refused a trigger, or asked
  whether its progress was allowed was handled in the wrong game: the Step
  stayed unfinished in the game it ran in. Each game's quest manager now
  listens to the objectives it starts.

- **When two games in one process run the same questline, ending or offering a
  Step in one no longer changes how it starts in the other.** When a Step was
  last ended, and whether a giver offered it, were written on the Step itself,
  and every game shares that Step. So after one game deactivated a Step,
  another game's start of it was taken for one that had already been ended:
  the Step went Live there, but On Started never fired and its triggers were
  never listened for. And after one game offered a Step through a giver,
  another game with no giver for it made the Step wait on its prerequisites
  instead of starting. Each game now keeps its own record of every Step and
  Quest.

- **When two games in one process run the same questline, an objective's world
  is its own game's.** An objective got its world from its Step, and the Step
  gave it the world of the game that loaded the questline last. So a Blueprint
  objective's nodes that need a world, such as a timer or a spawn, ran in the
  other game. An objective is now told which game created it.

- **When two games in one process run the same questline, both can wait on
  the same Quest.** What a Quest keeps while it waits on its prerequisites
  was written on the Quest itself, and every game shares that Quest: the
  activations that reached it, and the tag it was activated by. So the first
  game to meet the prerequisite started the Quest with both games'
  activations, and its history showed it entered once for each game. The
  other game, still waiting, then stopped recording that its activations
  were refused. Each game keeps its own now.

- **When two games in one process run the same questline, a completion in
  one is no longer taken for the same completion in the other.** A Quest
  answers once to each completion that completes it, and a Prerequisite Gate
  passes each completion on once, however many wires bring it. Both told
  completions apart by the Step that completed and the quest time, and kept
  the ones they had seen on themselves. Two games at exactly the same quest
  time gave one Step's completion the same identity, so in the second game
  the Quest did not complete and the gate did not pass its activation on.
  Each game keeps its own now.

- **A Quest that waits for its giver starts the entry wired to the outcome
  that reached it.** A Quest's Entry node has an output for each outcome
  that can reach the Quest, and a Quest with a giver is offered first and
  starts when it is given. The give started it with no outcome. So an entry
  wired to one outcome never started, only an entry wired for any outcome
  did, and the Quest's history said that no outcome had reached it. A Step
  that waits for its giver lost the outcome the same way in its history.
  The give now starts the node by the outcome it was offered with, also
  when a save is loaded between the offer and the give.

- **When two games in one process run the same questline, a node that waits
  in both keeps what each game activated it with.** A node that waits on its
  prerequisites or on its giver keeps what activated it until it starts.
  That was held by the node itself, and every game shares that node.
  So the game that reached the node last replaced what the other game's node
  went on to start with or pass on: a Prerequisite Gate passed on the other
  game's details, and Resolve Quest completed an offered Step with them.
  Each game keeps its own now.

- **When two games in one process run the same questline, ending its run in
  one no longer clears what a node is waiting with in the other.** Ending a
  run clears what each node in it was activated with. That cleared it for
  every game, so a node still waiting in another game went on to pass on
  nothing.

- **When two games in one process run the same questline, both can run the
  same Step.** The objective a Step was running was held by the Step itself,
  and every game shares that Step. So when a second game started the Step,
  the first game's objective was let go without being told, and the Step
  could no longer be completed there. Deactivating the Step in one game
  interrupted whichever game's objective had been started last. Each game
  holds its own objective now.

- **When two games in one process run the same questline, ending a Step in
  one no longer calls off its start in the other.** A Step that is ended
  while it is still starting gets no objective, and the count that tells the
  quest manager so was kept on the Step. So deactivating the Step in one
  game, at the moment another game was starting it, left it Live in that
  other game with no objective to complete it. Each game keeps its own count
  now.

- **When two games in one process run the same questline, a completion that
  one of them holds goes through with its own details.** What an objective
  completed with was kept on the Step until the completion went through, and
  unmet prerequisites can hold a completion back. If the same Step completed
  in another game in the meantime, the held completion went through with
  that game's trigger details, and passed those on. Each game keeps its own
  now, along with what the Step was started with.

- **A Quest that completes and starts again before it has finished starting
  no longer has its first start carry on into the second run.** A Quest
  starts what its entry leads to one node at a time. The first of those can
  complete the Quest on the spot, as a Step does whose objective finds its
  work already done, and the Quest's own outcome can be wired back to the
  Quest. The Quest then started again while its first start still had nodes
  to start, and that first start went on: it entered them a second time,
  which put a second entry in their history and raised Activation Failed,
  reason Already Live, for each Step the second run had just started. What
  is left of a start now stops once its Quest has started again.

- **A Prerequisite Gate that waits on a quest being entered passes one event
  on once.** When the same event both entered that quest and reached the gate
  by a wire, the gate passed it on twice. ENTRY RECORDED didn't say which
  event entered the quest, so the gate couldn't tell they were the same one.
  It says so now.

- **A waiting Quest that is activated again with its prerequisites met stops
  waiting.** It started, but still counted as waiting while it ran. This took
  a prerequisite that became met with nothing to wake the Quest, such as a
  NOT on a fact that was then removed.

- **A waiting Quest no longer starts after its questline's run has ended.**
  This took something that listens for an event and calls End Questline Run
  from inside it, when that same event meets the prerequisite of a Quest
  waiting in that questline. The run ended, and the Quest then started
  anyway. Now the Quest doesn't start.

- **A Step that turns an activation away keeps what it was started with.** A
  Step that is running or offered refuses another Activate Quest and raises
  Activation Failed. What the refused call passed in, such as its instigator
  and custom data, stayed on the Step. The Step's later events, COMPLETED
  included, then carried the refused caller's details in place of the ones the
  Step was started with, and an offered Step kept them while it waited for its
  give. A wire that reached the Step while it ran did the same with its
  origin. The Step keeps its own now. Activation Failed still carries what the
  refused call passed in.

- **A Quest that is activated again from inside its own ACTIVATED or STARTED
  is announced once.** A Quest counts as running only once something inside it
  runs, so a handler for its ACTIVATED or STARTED that activated the same
  Quest got a second ACTIVATED and a second STARTED for the one run. From
  inside ACTIVATED, what the Quest starts also began there, before the Quest's
  own STARTED. The second activation now joins the start that is under way:
  its entry is recorded, neither event goes out again, and what the Quest
  starts begins after its STARTED, once.

- **A Trigger component's fire no longer reaches a run that began during the
  fire.** One fire can go to several Steps. If handling it at one Step ended
  another Step's run and started that Step again, the new run's objective
  received the fire too, though the fire happened before that run began. It
  waits for the next fire now, as a Step that starts for the first time during
  a fire already did.

- **A Trigger component that watches a tag two running Steps share reaches
  both.** A Linked Questline placed twice gives each copy of a Step the same
  second tag. A Trigger component that watched that tag sent one fire for both
  copies, and only one copy's objective received it. It now sends the fire to
  each Step in turn.

- **A fire that skips a Step skips that Step's other tags too.** A Step whose
  run began during the fire is left out of it. The fire was still published on
  that Step's second tag, where a listener of your own would hear it. A tag
  that also names a Step the fire does reach still carries it, once.

- **A Custom Tag passed with a request reaches the events the request
  produces.** Custom Data and the Instigator were carried; the Custom Tag
  beside them was dropped. A Step started or offered with only a Custom Tag
  published ACTIVATED, ENABLED, and STARTED without it. DEACTIVATED did not
  carry the tag its caller passed. A questline started with one left it off
  its own events, and so did the ACTIVATION FAILED that answers a request
  for a Blocked questline or for a quest that is not loaded.

- **Block Quest, Clear Block, Deactivate Quest, and Resolve Quest take a
  Step's second tag when one Step has it.** Everything a Linked Questline
  places has a second tag, shared with the other copies of it. These four act
  on one placement, so they refuse a tag that names two. They also refused
  one that named a single placement, with a warning that it named two.

- **An Observer's Active Quest Tags lists a quest that starts while the
  component watches.** A quest heard while catching up went on the list at
  ACTIVATED, ENABLED, or STARTED. A quest heard live went on it only at
  ENABLED, so one that started with no Giver was never listed. Both now add
  at the first of the three.

- **Get Refusal History reports the current game's refusals only.** The list
  is not saved, and nothing emptied it. After a load, Reset Quest State, or a
  new game it still returned the refusals of the game before. Each of the
  three now empties it.

- **Deactivate Quest deactivates a Quest that has started with nothing
  running inside it.** A Quest counts as Live while a Step inside it runs.
  Between Steps, such as after one completes and before anything else
  starts, the call did nothing and sent no event. It now marks the Quest
  Deactivated and sends DEACTIVATED, as it does for a running one. The same
  holds for a questline started on its own, and for a call made from the
  Quest's own ACTIVATED.

- **Deactivate Quest cancels a Quest's wait on its prerequisites.** The wait
  stayed, so the prerequisite being met later still started the Quest. The
  Quest has started nothing at that point, so no event is sent and it is not
  marked Deactivated.

- **A trigger fired at a Step whose completion is held is refused.** The
  Step is still running, but its objective has completed, so the fire was
  dropped with no event. Observers now hear PROGRESS REFUSED with what the
  completion waits on: Blocked, an unmet prerequisite, or a hold.

- **Grant Once, Require Completion Count, and Require Fact work when a
  completion names no Instigator.** Each found the game only through the
  Instigator's world. With none, as after Resolve Quest called with no
  details, it could not read the quest's history or the fact, and it paid
  anyway with a warning. Each now reads the game that is making the grant.

- **A reward's variables no longer carry from one grant to the next, or into
  the next game.** See "A reward is granted from a copy" under Changed.

- **Get Child Quest Tags lists children in authored order.** It sorted them
  by the spelling of their tags, so Chapter_10 came before Chapter_2 and a
  Step named "Arrive" came before the Step that leads to it. It now uses the
  order *Is Quest Before* uses: the graph's own progression, with Order Bias
  applied.

- **A Step whose Objective Class is gone no longer compiles.** A class that
  was deleted, renamed, or moved left its path on the Step, so the Step
  compiled, started, made no objective, and stayed Live with nothing to
  complete it and nothing in the log. The compiler now refuses that Step and
  names the class, and refuses an abstract class the same way. A questline
  compiled before this logs an error when such a Step starts.

- **A completion can't end the questline twice through a utility node.** The
  compiler already refused a Step whose named outcome and *Any Outcome* were
  both wired to the same end node. It missed the same pair when one wire
  passed through a utility node on the way, such as *Grant Rewards* or *Set
  Blocked*, and it missed two wires from one pin. Each of those ended the
  questline twice for one completion: two On Ended events and two entries
  in its resolution history. All of them are now compile errors. A
  questline that did this needs one of the wires removed before it compiles
  again.

- **A prerequisite node's output can't be wired to an Activate pin through a
  reroute node.** Drawn directly, the editor always refused a wire from a
  prerequisite node's output to anything but a Prerequisites pin or another
  prerequisite node. With a reroute node in between it let the same wire
  through to an Activate or Deactivate pin, on a Step or a utility node.
  It now asks where the wire really starts and ends, in either order of
  drawing. A graph that already holds such a wire isn't changed.

- **Renaming a quest updates the nodes that target it in the same
  questline.** After a rename and a compile, a Set Blocked, Clear Blocked,
  or Deactivate Quest node that targeted the renamed quest kept the old tag
  until the questline was closed and opened again. The rename now reaches
  every object a loaded asset owns: a questline's graph nodes and compiled
  nodes, and instanced objects inside your own assets.

- **Deactivating a Step its Giver is offering clears the offer from the
  Step's record.** The record kept saying a giver had offered the Step, so
  C++ that then activated the Step past its Giver had it wait on its
  prerequisites the way an offered Step does.

### Documentation

- **The Extending page no longer says a traversal policy can be registered.**
  It described `FQuestlineGraphTraversalPolicy` as a replaceable seam with a
  registration on the editor module. There is no such registration, and the
  compiler, the schema, and the Data Resolver each make their own instance.
  A custom node type overrides the classification virtuals on its own node
  class, which the page's first tier already covers. The class's header
  comment made the same claim and is corrected.

- **The Data Resolver page lists what an export and import doesn't keep yet.**
  It had called the round trip lossless. That holds for nodes, their saved
  values, and wires between pins of the same kind. It doesn't hold for a wire
  whose input the tables can't name, such as an outcome wired into
  Prerequisites or anything but Deactivated wired into Deactivate. It doesn't
  hold for a Start Questline node, the order of several wires from one pin, or
  text typed into a cell. The list is under Known limits. In-place re-import
  doesn't move those wires.

- **The Facts Panel and Stale Quest Tags are under Tools > Debug.** The
  walkthrough, Building your first progression, and CONTRIBUTING gave the
  Unreal Engine 4 path, Window > Developer Tools. Session Frontend is under
  Tools too.

- **Saving and loading has a section of its own.** It's in Building your first
  progression, and says which nodes to use, when you can save, and what a save
  leaves out.

- **SimpleCore has its own README and docs.** They're in the SimpleCore plugin
  folder, and cover signals, world state, and the editor tools for projects
  that use SimpleCore with or without SimpleQuest.

- **The README is now a short introduction, and the reference moved to
  `Docs/`.** The README had grown to cover everything from installation to CI
  gating. It now says what SimpleQuest is for, what it does for you, and how it
  works in outline, then links to the rest. Every section it used to carry
  moved to a page of its own under `Docs/`: Installation, Building your first
  progression, Objectives, Reacting to quest events, Data Resolver, Extending
  SimpleQuest, Configuration, Architecture, a feature tour, and the roadmap.
  A link to a README section from outside the repository now opens at the top
  of the README, where the Documentation table lists where each one went.

- **The docs no longer say catch-up serves late-joining players.** The feature
  list and the SimpleCore description named late-joining players and
  join-in-progress among the cases late registration covers. Those are
  multiplayer cases, and multiplayer replication is planned for the Pro module
  after 1.0. Streaming levels, spawned actors, and restored saves are what it
  covers today.

- **The docs said re-import refuses to move a node to another container. It
  doesn't.** The Data Resolver docs, and the 0.7.0 release notes, listed that
  move among the structural changes a re-import refuses. Moves have worked
  since 0.7.0: the node keeps its identity, its properties, its position, and
  anything inside it, and one undo reverses the move with the rest of the
  apply. Changing a node's class is still refused, and so is a wire that would
  cross a container boundary.

- **The docs said a Blueprint subclass of the quest manager can override its
  lifecycle hooks. It can't.** Extending SimpleQuest offered a Blueprint
  subclass of `UQuestManagerSubsystem` alongside a C++ one. A Blueprint
  subclass can be set as the manager class, but the hooks are C++ virtual
  functions, so it has nothing to override. The page now says so.

- **The docs said all four components replay recorded state to an actor that
  arrives late. The Reward Recipient doesn't.** Grants are live-only: a grant
  reaches the recipients that exist when it is granted, and one that spawns or
  streams in later never sees it. The Giver, Observer, and Trigger components
  do catch up, as the page said.

- **Reacting to Quest Events now lists every pin on the Observe Quest
  Lifecycle node.** The page left out On Activation Failed and On Progress
  Refused, and listed On Completed under the wrong phase.

- **The docs said Add Progress publishes exactly one event per call. It
  doesn't.** It reports progress each time, and at the threshold it completes
  as well. Objectives and the function's own description now say so.

- **The docs now explain Resolve Quest.** Building your first progression has a
  new section, Completing a quest yourself: what the call does to a quest that
  is running, not activated yet, finished, or Blocked, and what Force Forward
  Activation changes. The node itself now has a tooltip.

- **The docs now explain blocking.** Building your first progression has a new
  section, Blocking a quest: what a block refuses, what happens when it
  clears, and what it reaches inside a Quest.

- **Seven more action nodes have tooltips:** Start Questline, Activate Quest,
  Give Quest, Deactivate Quest, Set Quest Blocked, Clear Quest Blocked, and
  Reset Quest Run State. Two descriptions of blocking were also wrong. The
  graph menu said Set Blocked deactivates its targets, which it does only with
  Also Deactivate on, and On Blocked's description on Observe Quest Lifecycle
  said it always comes with On Deactivated.

- **The docs said a C++ subscription behaves the same as the Observe Quest
  Lifecycle node. It doesn't.** The node tells a late listener what the quest
  already did. `SubscribeToQuestEvent` only hears what is published after you
  subscribe. Reacting to quest events now says so, and links to a new diagram
  of a Step's lifecycle.

---

## [0.9.2] — 2026-11-25 — Level Changes and Game Resets

This release was prompted by an issue raised by an adopter concerning level
transitions. Thank you to **kevinpbuckley** for identifying that questlines could
not be easily scoped to a given level, such as the case where a questline should
run the progression throughout a single level and reset anytime the player leaves
and later restarts the same level. Investigation of this gap revealed that the same
oversight presented complications for other common operations like loading a save
mid-session and starting a new game from a menu, prompting the creation of two new
Blueprint library functions that afford questline teardown on demand along with a 
handful of internal fixes.

### Added

- **End Questline Run ends a questline's run and keeps its history.** A new
  Blueprint node, `USimpleQuestBlueprintLibrary::EndQuestlineRun`, for content
  that is meant to run more than once in a play session. Everything the run
  has in progress is torn down: objectives in play, steps waiting on a giver or
  a prerequisite, armed Prerequisite Gates, and held advancement. Nothing wired
  to a Deactivated output fires, and observers fire a Deactivated event whose
  Source is the new `Run Ended`, so a HUD can tell it apart from a failure. What
  the run already did stays done: Started, Completed, and the resolution
  history are untouched, so anything you derive from them, such as a level
  unlock, survives.

  SimpleQuest keeps progression across level changes by default, and it does
  not decide what a level change means. That belongs to your project. If a
  questline lives entirely inside one level and its progress should be torn down 
  with that level, call this from that level's End Play, once for each questline the 
  level owns, while the level's actors still exist. Whether the questline can start again 
  afterward is controlled by its Resettable Replay setting, so turn that on in the 
  questline's Graph Defaults. A questline that isn't loaded has no run, so 
  the call does nothing, and it is skipped while a loaded save is waiting to restore.
  - Thanks to **kevinpbuckley**, who reported this in
    [issue #25](https://github.com/TheGeebus/SimpleQuest/issues/25) with a
    precise diagnosis of why a questline couldn't be replayed.

- **Reset Quest State returns SimpleQuest to a fresh game state without restarting.**
  A new Blueprint node, `USimpleQuestBlueprintLibrary::ResetQuestState`, for a
  player who quits to your menu and starts over. Until now every questline's
  Started record survived that trip, so Start Questline skipped everything.
  Every run ends, and all World State facts, all quest history, and quest time
  are cleared. That includes any game facts you keep in World State, so restore
  anything meant to outlive a reset by some separate means afterward. Like
  loading a save, it replaces state without announcing each change, so refresh
  any UI that outlives the level change.

### Changed

- **On Objective Deactivated now also runs on a load.** Applying a snapshot
  now replaces the session instead of merging into it: every run in progress
  ends first, with no events published, and each running objective's
  deactivation hook fires with reason Interrupted so it can unsubscribe. This
  covers Apply Quest Snapshot, Restore Quest State, and
  `UQuestStateSubsystem::ApplySnapshot` from C++. Unsubscribing there is
  correct. Anything else that treats Interrupted as a failure needs a look.

- **`EDeactivationSource` has a third value, `Run Ended`.** A Blueprint Switch
  on it gains a pin, and C++ that assumes anything other than External is
  Internal now has a third case. It arrives on Deactivated and Unblocked
  events when a run is ended.

### Fixes

- **Loading a save during a play session now ends running objectives first.**
  A step that was live both in the running game and in the save kept its
  running objective, so its saved progress was never applied and it kept
  whatever it had captured before the load. A step live in the running game
  but not in the save kept running too, and could still complete. Running
  objectives now end first, and the save's are rebuilt from a clean slate.

- **A Prerequisite Gate waiting on its prerequisite can now be disarmed.** A
  gate has no tag of its own, and the check that cancels a waiting activation
  looked for one, so an activation that bypassed prerequisites left the gate
  armed. For the same reason a gate never re-checked itself when an advancement
  hold released; it waited for one of its facts to change.

- **Prerequisite Rules re-check after a load.** A snapshot restores facts all
  at once, without the per-fact events rules listen for, so a rule stayed as
  the save left it. After a reset, a rule that holds by default, such as a
  NOT, would have stayed unpublished until one of its facts changed.

- **A Step with Target Classes no longer counts a fire twice on a replay.**
  This reaches only a game that publishes trigger fires on the
  `SimpleQuest.Channel.QuestTrigger` channel itself. Each activation added the
  Step's class filters again and nothing removed them, so a Step that ran twice
  forwarded each matching fire twice. Fires from a Quest Trigger Component go
  to the step's own channels and were never affected.

---

## [0.9.1] — 2026-10-16 — Tag Scanning and Picker Improvements

A fix release, most of it found by putting SimpleQuest under continuous
integration: the stale-tag scan's exit code now means what it says, an empty
observed-tag row no longer reads as a stale tag, the Stale Quest Tags panel no
longer reports false stale tags when the editor opens, the demo project opens
cleanly on UE 5.8, and the plugins' test fixtures are gone from your tag
pickers. Built from a fresh clone and run through the full test suite on Unreal
5.6, 5.7 with Electronic Nodes, and 5.8.

### Fixes

- **The stale-tag scan's exit code now means what it says.** The headless
  `StaleQuestTagsScan` promises `0` clean, `1` stale references found, and `2`
  the scan could not complete, and two things violated it. A clean scan
  exited `1` whenever anything else in the process logged an error, such as an
  engine deprecation in a project's `.ini`. And a level or actor Blueprint that
  failed to load was skipped without logging, so a scan that never looked at
  part of the project could exit `0`. The exit code is now the scan's own, and
  an asset it could not load is named in a warning and makes the result `2`.
  The JSON report gains `worldLoadFailures` and `blueprintLoadFailures`.
  `QuestPlanScan` had the same first problem and gets the same fix.

- **The stale-tag scan no longer reports an empty observed-tag row as a stale
  tag.** A row added to a Quest Observer's `ObservedTags` in the Details panel
  and never given a tag came out of the scan as the stale tag `None`, and made
  the headless scan exit `1`. The runtime treats that row as unset and ignores
  it, and the scan now does the same.

- **The Stale Quest Tags panel no longer lists false stale tags when the editor
  opens.** A panel left open when you closed the editor is rebuilt as the
  editor starts, and it scanned right away - seconds before the compiled
  questline tags are registered - so every questline tag in the open level
  showed as stale until a manual scan cleared them. The first scan now waits
  for the tags to register; until they do, the panel says it is waiting and its
  scan buttons are disabled.

- **Full Project Scan's progress bar now moves.** It sat at 0% for the whole
  scan and then closed. It now advances through actor Blueprints and unloaded
  levels, and a second line under the bar names the Blueprint or level being
  checked.

- **The demo project opens cleanly on UE 5.8.** Its `DefaultEngine.ini` set
  `r.Mobile.VirtualTextures`, which 5.8 deprecates with an error and a stack
  trace at every startup. The line only restated the default, so removing it
  changes nothing on earlier engines.

- **Tag pickers no longer list the plugins' test fixtures.** Twenty-nine tags
  that exist only for SimpleQuest's and SimpleCore's automation tests, such as
  `SimpleQuest.Questline.HoldFixture` and `SimpleCore.DedupeFixture`, were
  registered whenever the editor loaded the plugins, because every editor build
  compiles the tests in. They showed up in the tag pickers of every project
  using the plugins: in the `SimpleQuest.Questline` picker on quest components,
  and in any picker not filtered to a category. Each test now registers its
  tags when it starts and removes them when it ends, so outside a test run they
  don't exist. Shipping builds never had them. If you write your own automation
  tests, the helper the plugins' tests use is public:
  `FScopedFixtureGameplayTags`, in SimpleCore's
  `Utilities/ScopedFixtureGameplayTags.h`, registers a test's tags for as long
  as it lives.

### QuickStart

- **A door panel in the QuickStart map no longer carries an empty
  observed-tag entry.** It did nothing at runtime, but the stale-tag scan
  reported it.

### Documentation

- **The roadmap no longer promises a version number for planned work.** Most
  planned rows named the release they would ship in, and the sample project was
  still listed for 0.9.0 after 0.9.0 shipped as the written walkthrough. Planned
  work now carries a quarter and a status, shipped work keeps the version it
  shipped in, and 1.0 is the only release named ahead of time. The guided
  on-ramp reads *In progress*: its walkthrough shipped in 0.9.0, and the
  step-by-step first questline is still to be written.

- **The walkthrough's closing page describes its own order correctly.** *The
  Step node, assembled* said its sections followed the order the ideas arrived;
  they follow the order you configure a Step, which is what the README says. It
  now also says it applies to every questline graph, not only the tutorial's.

- **The scan scripts describe `UE_PATH` the right way round.** The headers of
  `RunStaleQuestTagsScan` and `RunQuestPlanScan`, in both their `.bat` and
  `.sh` versions, said the path written in the script wins over the `UE_PATH`
  environment variable. The environment variable wins. The `.bat` usage notes
  now also show how to quote `-OutputJson=` from PowerShell, and all four
  scripts drop the byte-order mark that made `cmd` reject the first line of a
  `.bat` under a UTF-8 console.

---

## [0.9.0] — 2026-10-11 — The Written Walkthrough

The written walkthrough, finished - a chapter per idea, start to end, each one a
room you play before it explains itself, and a closing page that puts the Step
node back together out of the eleven rooms that taught it;
the quest components stop inheriting from each other - four distinct roles built
on a new SimpleCore component that watches world state facts, which is the one
change in here that can break a project, and which an actor relying on an
inherited surface will need one added component to answer;
compatibility with Unreal 5.6, 5.7, and 5.8 verified rather than asserted, and
the four deprecations and one load failure that verifying it turned up; the
Prerequisite Examiner made truthful - every state it advertised is now produced,
and every node it can pin evaluates; a crash found by doing what an author will
do - saving assets while playing; a routing rule that now says one thing for both
role components; one order for every list of quest content, so a reload shows
what the player was just looking at; and a fact subscription that can be told
what is already true instead of having to go and ask.

### Added

- **A questline can now be closed from a graph, not only opened.** *Start
  Questline* has always had no counterpart: a questline could be launched as a
  unit and then had to be taken apart a Step at a time, or blocked, which is a
  different thing - blocking is a gate that stays shut, and a finished questline
  is simply finished. The new **Deactivate Quest** node, under *Flow Control*,
  names one or more quests and tears them down without blocking anything, so
  they can be started again immediately. It accepts a Step, a container, or a
  whole questline's tag. Given a questline, the teardown runs through that
  questline's own *Entry* node and its *Deactivated* output, so the graph being
  closed is the one that decides what closing it means - and because a
  questline's running state is derived from its Steps rather than stored
  separately, it leaves the HUD and every query consistent without any
  bookkeeping of your own.

- **The graph's debug overlay can report one placement at a time.** A questline
  placed in several graphs - or twice in one - runs as several instances at
  once, and every lifecycle fact is written at every one of a node's addresses,
  so the address a Step has inside its own asset belongs to all of its
  instances. Opening that asset during play therefore showed them merged: a
  node read Live when any instance of it was. The graph editor's toolbar now
  ends with a placement picker, in the spot and the shape Blueprints use for
  their debug object: it lists the placements running right now, and choosing
  one narrows the halos, the gating rings, the refusal pulses, and the
  Prerequisite Examiner's tints to that instance. It reads *All placements*
  until you choose - the merged view, and the only thing a singly-placed asset
  can mean - and it resets when play ends.

- **Prerequisite Gate nodes can be examined.** Right-click a gate and choose
  *Examine Prerequisite Expression*, as on a content node. A gate compiles to a
  utility instance with no tag of its own, so the manager gained a lookup by
  authored node guid - `FindNodeInstanceByAuthoredGuid`, virtual and under the
  same replacement-contract note as `FindNodeInstance` - and the PIE debug
  channel falls back to it for tagless nodes. A gate whose expression is unmet
  now also wears the overlay's gating ring, through the same lookup.

- **An Activation Group can close a route as well as open one.** A group's
  *Exit* node fires when anything publishes the group's tag, and its output
  could already start whatever it was wired to. Wired instead to a node's
  *Deactivate* input it did nothing at all, and said nothing about it: the
  connection was accepted, the compile was silent, and the wire simply never
  arrived. An Exit now tears down as well as starts, so one published tag can
  close the long way around and open the shortcut in the same moment - which
  is what a group is for. When an Exit does both, the teardown runs first and
  the activation second, so the route being opened is the one you end up on;
  the other order lets a deactivation cascade reach what was just started and
  undo it.

- **Content nodes carry an *Order Bias*, for the cases where the graph's own
  layout reads wrong.** Quest content is listed in authored order everywhere now
  (see *Changed*), and that order is read from the graph: top to bottom for
  parallel branches, left to right for flow, which is how these graphs are
  already arranged. Order Bias is the override for where that is not the intent.
  It is a signed whole number defaulting to 0 - higher sorts earlier, negative
  sorts after everything unset - so eleven chapters with nothing authored still
  come out 1 to 11, and the property is reached only where the arrangement is
  wrong. It is a nudge off a computed default, not a position: nothing in it
  suggests that 7 means seventh.

- **A fact subscription can be told what is already true.** `Subscribe To Fact
  Added`, on the SimpleCore Blueprint library and as a C++ method on the world
  state subsystem, wires the ordinary subscription *and* delivers every matching
  fact that is already asserted - so a component spawning into a world where the
  power is already on hears about it instead of having to go and ask. Both halves
  happen inside the one call, so no publish can land between them and be seen
  twice. A replay reaches only the subscriber that just arrived; nothing is
  published and nobody else on the channel sees anything. The event carries a
  `Catch Up` flag that reads as *this is already true* rather than *this just
  happened*, which is the distinction a handler that plays a sound or a flourish
  needs and one that sets state can ignore.

  Removal is deliberately not replayed. A fact being absent is the condition of
  nearly every tag that exists, and a removal that already happened is a moment
  that has passed - delivering it late would assert that something just happened
  when it did not. If *it was true once* matters to you, record that as its own
  fact.

- **And a fact becoming false can be subscribed to as well.** *Subscribe To Fact
  Removed* is the counterpart, on the same Blueprint library and as a C++ method,
  and it is the simpler of the two: nothing is replayed, for the reason just
  above. It adds no behavior the signal bus did not already have - what it adds
  is an answer. The missing node read as *removal is not observable* and sent
  people hunting in the bus for something that was there all along.

- **A Blueprint can now stop listening to one channel without dropping
  everything else.** Cleanup had two settings and no middle: *Unsubscribe
  Listener*, which drops every subscription an object holds on every channel, or
  nothing at all, since the per-subscription form needs a handle no graph can
  hold. A widget watching two unrelated channels had to give up both to stop
  hearing one. The new **Unsubscribe From Channel** node names a channel and
  clears that object's bindings on it, leaving everything else intact. It drops
  *every* event the object has bound to that channel, which is what stopping a
  channel means, and it returns how many it removed - the difference between
  *nothing was listening* and *something was, and now is not*. Worth knowing: a
  silent zero is exactly how a leaked subscription hides.

- **SimpleCore has a component now, and it watches world state.** Add **Simple
  Core Observer** to any actor, list the fact tags it cares about, and bind *On
  Fact Added* and *On Fact Removed*. That is the whole configuration. The tag
  picker is deliberately unfiltered, because facts belong to whoever writes them
  - a weather system's `MyGame.Weather.Raining` is as valid here as anything a
  quest publishes, and the component cannot tell the difference. Watch a parent
  tag and everything beneath it arrives, each delivery carrying the specific
  fact's own tag.

  It answers one question - *is this true* - and answers it from the moment it
  registers rather than only from the next change, because every matching fact
  already asserted is replayed to it on arrival, flagged as a catch-up delivery.
  A door that should be open because the power came on before it spawned is open.

  You can also leave the list empty and call *Add Observed Fact* at runtime, which
  is the better shape when something the owning actor already knows should decide
  what to watch - one variable deciding, rather than the same tag authored twice.

  This is the component the quest components are now built on, so all four of them
  can watch facts without being observers of anything (see *Changed*). SimpleCore
  had only subsystems and a Blueprint library before this.

  **The example wall sconce is now built this way**, and it is worth opening: it
  carries this component and no quest component at all. It lights when a fact is
  true and goes dark when it stops being true, and it has no idea whether a quest
  wrote that fact, a prerequisite rule did, or a Blueprint did it by hand. That was
  always the promise of a fact - the walkthrough's prerequisites chapter says a
  door, a light, and a rule all read the same published tag without caring who
  wrote it - and until now it was true of the fact but not of the component you
  would reach for to act on one.

### Changed

- **A Trigger's watched Steps are no longer observed for broadcast.** A Quest
  Trigger has always put the Steps it can fire onto its own Observer delegates,
  so binding *On Quest Started* reported them without listing them anywhere.
  That was a convenience with a sharp edge: the component's *Observed Tags* no
  longer described what the component reported, and one component serving as
  both a trigger and a display would show its own buttons in its own log - on
  whatever the display happened to be showing, since the watched Steps outlive
  any change to *Observed Tags*. *Step Tags To Trigger* now arms the trigger and
  nothing else, and *Observed Tags* means exactly what the details panel shows.
  To follow a watched Step on the Observer delegates, add it to *Observed Tags*
  as well - one line, and visible. **Nothing about firing changed**, and a Quest
  Giver still reports the quests it gives without listing them.

- **Deactivation pins sit across from each other, so a teardown chain draws
  straight.** A node's *Deactivate* input and its *Deactivated* output are now
  anchored to the bottom of the node rather than following the activation pins
  down the left and right edges. Wire one node's *Deactivated* into the next
  node's *Deactivate* and the orange wire runs level instead of sloping, which
  is what lets a chain of them read as one run of plumbing rather than a tangle
  crossing the activation wires above it.

- **Reroute nodes take the color of the wire they are sitting on.** A reroute
  dropped onto a prerequisite wire stayed the color of the pin it came from, so
  a condition could change color halfway along its length. Two things were
  wrong: reroutes were only picking up a color when a connection was made in
  certain ways and not when it was drawn by hand, and the color was being read
  from where the wire *starts* rather than where it *ends* - which is what
  decides a wire's appearance, since an outcome plugged into a *Prerequisites*
  pin is a condition for its whole length. Reroutes now re-read their color
  whenever anything on either side of them changes.

- **The Prerequisite Examiner shows five states per condition, and everything
  it can pin evaluates.** A condition on a source node reads grey before the
  source has activated, amber while it is Live or waiting on a giver, green once
  the fact it checks is present, and rust when the source ended without
  producing it. The panel's tints always listed the first two; nothing produced
  them, so every unmet condition read rust from the moment the room opened.
  Pinning an AND, OR, or NOT, a Prerequisite Rule's Entry or Exit, or a Fact
  Tag or Outcome node showed blank boxes, because none of those has a runtime
  instance to evaluate against. The examiner now finds the content node or gate
  the pinned expression feeds and evaluates as that, folds a combinator to
  Satisfied or Unsatisfied from its inputs, and correlates Fact and Outcome
  leaves by their tag under a *Fact:* row header. One nuance on replay: the
  Started and Completed anchors persist, so a re-gated condition reads rust,
  not grey, until its source goes Live again.

- **The AND node's output pin is *PrereqOut*, the name OR and NOT already
  use.** It was *Out*, which the editor's pin-role table did not recognize, so
  any walk out of an AND - the examiner's, for one - stopped there. Saved graphs
  migrate on load, one log line per AND node, and the tutorial graphs that carry
  one are re-saved. The Data Resolver writes the combinator edge as
  `feeds-prereq(PrereqOut)` and still imports `feeds-prereq(Out)` from an older
  export, so existing DataTables round-trip unchanged; the mapping picker no
  longer offers *Out*.

- **The graph's hover highlight sits outside the PIE halos.** It was drawn at
  the lifecycle halo's own size one layer beneath it, so a hovered node with
  state showed the two colors blended through the glow. The hover band now
  steps out to the next ring - outside the lifecycle halo when one is drawn,
  outside the gating ring when that is - and draws on top of both, so the
  three read as evenly spaced concentric rings.

- **The Trigger component routes its subscriptions exactly.** Its own five
  subscriptions, the observer bridge for `Step Tags to Trigger`, and tags added
  at runtime all use exact routing, matching the Giver. Nothing changes for a
  Step tag - Steps have no descendant tags, so hierarchical and exact delivered
  identically - and authoring the asset-form spelling of a placed Step still
  works, because a Step's publishes carry each of its addresses as a channel of
  its own. What it rules out is a container tag in the list fanning every inner
  Step's events onto the trigger's delegates while the trigger can never fire
  one, a container being never Live. The activation guard's warning now says
  what it checks.

- **Quest content is listed in one order, everywhere, and a reload reproduces
  what the player saw.** Each surface that shows content in a list used to
  invent its own order, and they disagreed - so the same chapter could appear in
  one order during play and another after loading a save. There is now a single
  rule behind the cascade, catch-up replay, the outliner, and the sidebar.
  Content inside a graph is ordered by its place in the authored progression:
  the compiler walks the graph from its entry points, so a node is always listed
  before anything it activates, and siblings follow the graph's layout unless an
  *Order Bias* says otherwise. Questlines started on their own are a different
  question - nothing in either asset refers to the other, so there is no authored
  order to read - and those are listed by when they actually started, which is
  also exactly the order they appeared in during play.

  Two consequences worth knowing. A parent is always listed before its children,
  which is what lets a list widget nest by arrival without sorting anything
  itself. And because the authored order is settled when the graph compiles,
  **questlines authored before this release need recompiling to pick it up** -
  *Compile ▸ All* in any questline's toolbar does the project in one pass.
  Nothing about the graph changed, so nothing prompts you.

- **Node title colors ship with the palette the QuickStart graphs use.** The
  entry, active-exit, and utility node defaults are the tuned values rather than
  the originals, so a fresh project matches the screenshots in the walkthrough
  without touching the visual settings. The unused graph-outcome color is gone.

- **Unsubscribe Listener's pin says what it is.** The node's one input was
  labeled *World Context Object* while what it actually took was the object to
  unsubscribe - it had always used that pin for both jobs, so the behavior was
  right and only the label was wrong. The pin is now *Listener* and defaults to
  *self*, so the ordinary case needs nothing wired at all; wire it only to
  unsubscribe some other object. **A graph that wired the old pin needs
  reconnecting** - the value it was passing is the value the new pin wants, so
  the fix is the same wire into the renamed pin, or no wire at all when the
  target is the graph's own actor.

- **The quest components are four peers instead of a chain, and that will break
  Blueprints.** They used to inherit from each other: an observer at the bottom,
  a trigger built on it, and a giver built on *that*, with the reward recipient
  off to one side. So a Trigger silently *was* an Observer, and a Giver was both.
  Convenient - and the cause of three separate pieces of machinery whose only job
  was refereeing what a child injected into its parent's surface, including the
  one that made a trigger's own buttons show up in its own event log. All four are
  now distinct children of the new Simple Core Observer component, inheriting
  infrastructure and nothing else.

  **What to check is one question: do you have a Trigger or a Giver with no
  Observer beside it, binding a lifecycle event?** That binding is now dead. A
  Trigger has lost *Observed Tags*, *On Any Quest Event*, and the twelve typed
  lifecycle delegates. A Giver has lost those *and* the trigger surface - *Step
  Tags To Trigger* and its role delegates. Nothing fires differently; the events
  publish exactly as they did. A flat component simply only reports what its own
  role is about.

  **The fix is to add the component for the job you were relying on.** An actor
  that fires Steps *and* reports a quest's lifecycle takes a Quest Trigger
  Component and a Quest Observer Component, and says so in its component list
  instead of getting the second one by accident. Each component also keeps or
  gained its own role events: the Giver's *On Quest Given* and *On Give Refused*
  are new this release and report only the gives that giver made, which the
  inherited route could never do. The walkthrough's archive console went through
  this migration itself - one component became two, and the chapter about
  observers now shows an observer.

- **A deprecated watched-step list is gone, along with two functions that read
  it.** `WatchedStepTags` was superseded by *Observed Tags* and kept for
  compatibility, but it was never a saved property and nothing ever wrote to it,
  so it has been permanently empty for its whole life. *Get Registered Watched
  Step Tags* and its C++ sibling therefore always returned nothing, and the Stale
  Quest Tags panel scanned a field that could never hold a stale tag. All three
  are removed. If a graph calls that node, it was reading an empty container;
  *Observed Tags* is where the answer lives.

### Removed

Everything here has been warning at compile time for a release, with the
replacement named in the warning. If your project compiles clean today, nothing
in this section affects you.

- **Four reward preview functions are gone, replaced by two that answer more.**
  *Get Advertised Rewards For Any Outcome*, *Get All Advertised Rewards By
  Outcome*, *Get Questline Rewards*, and *Get Questline Rewards From Asset* all
  predated **Get Advertised Rewards**, which returns every channel a tag pays
  keyed by outcome - node rewards and the questline's own completion rewards in
  one answer, with `SimpleQuest.Outcome.AnyOutcome` as a key in its own right.
  Use it, or **Get Advertised Rewards From Asset** for the cold catalog case
  where no game is running. Each removed function was a narrower slice of that
  same picture, and keeping four doors onto one room meant four things to keep
  honest.

- **Scaled Amount Reward is gone. Use an Amount Reward with a Scale By Recipient
  modifier.** It fused a source with a transform, which is why *scaled loot*
  would have needed a second class of its own, and a scaled anything-else a
  third. The replacement pair behaves identically for the case it covered and
  composes with every other reward source, which is what the modifier layer was
  built for. It has been hidden from the class picker since 0.8.0, so no new one
  could be authored, and the compiler has warned once per node still holding one.

- **The Quest Loot Table data asset is gone. Use the Loot Table.** Loot moved to
  a DataTable in 0.8.0 - bulk-editable, diffable, importable from a spreadsheet -
  and the data asset stayed one release so existing questlines kept loading while
  their rows were re-authored. A Loot Table Reward's *Loot Table (legacy)* field
  goes with it, along with the fallback that read it when the DataTable was
  empty. A reward still pointing at a data asset now simply has no table, which
  the log says plainly at grant time.

  The old class name is not being reclaimed, and that is deliberate: a questline
  saved against the data asset would resolve its reference to the DataTable
  wrapper, which cannot hold its data. A clean *asset not found* is recoverable;
  a quiet resolve to the wrong type is not.

### Fixes

- **A component subscribed to overlapping tags at two different moments
  received every shared event twice.** A component takes its authored
  subscriptions when it registers, and can take more later through *Add
  Observed Tag*. Where the two sets overlapped, the same handler was treated as
  two different ones, so the protection against repeat delivery never
  recognized it. Anything bound to that component ran twice per event - a log
  gained a second row, a counter counted double, a flourish played over itself.
  Components with a role of their own were the most exposed, since a Giver or a
  Trigger that also observes its own questline brings subscriptions alongside
  the authored ones. Repeat delivery is now collapsed on both delivery paths,
  including the single-channel one that most events take and that had no such
  protection at all.

- **The Stale Quest Tags tool missed stale entries on a Trigger or a Giver.**
  The tool walks every component on an actor and reports any tag that no longer
  exists, but it stopped at the first kind of component it recognized - and
  because a Quest Giver is also a Quest Trigger, which is also a Quest
  Observer, only one of each component's tag fields was ever reached. A Giver
  carries four authored tag fields and exactly one of them got checked. So a
  Trigger or a Giver holding a stale entry in *Observed Tags* or *Watched Step
  Tags* reported clean, and the components carrying the most tags were the
  least examined. Every authored tag field on every component is now checked,
  so a single component can report several entries, each named by the field it
  came from - expect the panel to find things it used to walk past. It also
  labeled a Trigger's step tags *Step Tags To Watch*, which is no longer that
  field's name; it now reads *Step Tags To Trigger*.

- **A reroute node can no longer sneak a second wire from one outcome into the
  same condition.** An outcome may feed a combinator once; a second wire from
  the same outcome would make the condition depend on one thing twice. Dragging
  from the combinator to create the reroute was refused correctly, but dragging
  from the outcome pin first and then connecting that reroute to a second
  condition input was allowed - the check that catches it was running on one of
  those two routes and not the other. The rule now lives in one place and every
  route asks it, including the one through reroutes.

- **A questline that is started, stopped, and started again reports its end
  every time.** Starting a questline wrote its running state without clearing
  the stopped state left behind by an earlier teardown, so on the second run it
  carried both at once. The next teardown recognized that pair as inconsistent,
  cleared the state correctly, and skipped re-announcing the end - on the
  reasoning that listeners had already been told, which was true of the previous
  run rather than the current one. Anything that listens for the announcement
  instead of polling the state, the quest sidebar among them, never heard that
  the questline had ended, so it kept showing it after the first run. Individual
  quest nodes already cleared the stale state when they re-activated; questlines
  now do the same. Reachable from any questline launched by *Start Questline*
  and then deactivated, which the new *Deactivate Quest* node makes easy to do.

- **The Quest State panel's *Entries* tab reports every start, not only wired
  ones.** A Quest or a placed questline records how it was entered - from which
  node, on which outcome, credited to which actor. That record was only written
  when an outcome-carrying wire started it, so the three other ways a container
  starts wrote nothing at all: a chapter opened by a prerequisite gate, a Quest
  started by a game system calling *Activate Quest*, and a questline launched by
  a *Start Questline* node were absent from the tab entirely, with no row to say
  they had ever begun. All four now record, and the *Provenance* column is what
  tells them apart - *ChainCascade*, *ExternalAPI*, *GiverGate*, or
  *InitialEntry*.

- **SimpleQuest no longer fails to load when Electronic Nodes is installed but
  not enabled.** The optional Electronic Nodes integration decided whether to
  build itself by looking for EN on disk, and then for an explicit
  `"Enabled": false` in the project file. A project with EN installed - for some
  other project, at some other time - but never enabled in this one matched
  neither test, so the integration was compiled and linked against a plugin that
  was never loaded, and the editor then refused *all* of SimpleQuest with an
  error naming a module you had never heard of. The build now asks Unreal
  whether EN will actually be enabled for what it is building, so a project that
  says nothing about EN simply gets no integration and loads normally. Unreal
  5.7 and later only - earlier engines never built the integration at all.

- **SimpleQuest builds without deprecation warnings on Unreal 5.8.** Four of the
  engine APIs it used were deprecated there: the searchable combo box header
  moved from ToolWidgets to Slate, the connection drawing policy's mouse
  position was renamed, a graph node attribute the engine no longer reads was
  retired, and the gameplay tag manager's last-chance registration hook was
  replaced. Each now resolves to the right spelling for the engine compiling it,
  so 5.6 and 5.7 are untouched and 5.8 is clean. This had been a hard build
  failure for any project compiling with warnings as errors.
  - Thanks to **Buckley603**, who reported three of the four.

- **`SimpleQuest.RoundTrip` returns a verdict again.** The command proved its
  artifacts belonged to the run in progress by comparing their timestamps
  against the moment it started - but Unreal reports a file's timestamp to the
  nearest whole second, while the clock it was compared against carries
  milliseconds. Any round trip that finished inside one second therefore read
  its own fresh output as older than itself and aborted with no verdict, which
  small questlines on fast machines did every time. The check no longer consults
  a clock at all: the export reports back through the same channel the editor
  panels listen to, so a step that runs and *refuses* is now named, along with
  the reason it gave, instead of being reported as a stale folder.
  - Thanks to **Buckley603**, who reported it with two reproductions and the
    likeliest wrong explanations already ruled out.

- **A JSON export no longer reports a questline as changed because of its
  reroute nodes.** The writer recorded how many reroute nodes the export had
  collapsed - a note about the export, not about the questline - and the
  round-trip check, which compares the exported files, saw that note differ on
  every run, because a reimported copy has no reroute nodes left to collapse.
  Any questline containing one reported a mismatch that was not there. The count
  is no longer written into the file; it is still reported in the export's
  summary line, which is where it was always meant to live. Files written by an
  earlier version still load, and the TSV writer never recorded it, so the two
  formats now describe an export the same way.

- **A caught-up STARTED no longer names the player as the giver of a cascaded
  Step.** The entry record credits one actor per start - the giver for a give,
  and by design the completer of the source for a cascade, so rewards and the
  next Objective can see who did it - and `Get Last Giver Actor` returned that
  actor for every start. A subscriber catching up on a cascaded Step therefore
  received a STARTED with a giver the live event never carried, and the Facts
  Panel's Entries tab listed the player under *Giver*. The accessor now answers
  only for a give, `Get Last Instigator Actor` is the generic read, catch-up
  uses each where the live path does, and the Entries column is named for what
  it shows: *Instigator*, read beside *Provenance*.

- **Recompiling a questline during a play session could crash the next
  questline-level reward grant.** Compiling a registered graph moves the previous
  compile's node instances and questline rewards out of the asset, and the
  running manager kept the nodes alive but held the rewards by bare pointer, so
  the next garbage collection freed them and the next chapter to complete
  granted from freed memory. The manager now owns a reference to the rewards it
  grants from, exactly as it does for nodes: a running session keeps the compile
  it started with, and the new one takes effect the next time you play. The
  compiler says so when a graph is compiled while a session is running, since
  from the viewport nothing changes and that reads as a failed compile rather
  than a deferred one.

- **Same-tick siblings arrive in authored order rather than the order the wires
  were drawn.** Two Steps activated by one completion published in the order
  their wires happened to be connected, so a list that appends rows as events
  land could show Step Three above Step Two. The compiler now puts every routing
  list into authored order once, after wiring, which makes arrival order correct
  for anything that consumes it - without that consumer knowing this exists.

- **Catch-up no longer replays content in a different order from the live run.**
  The replay fan-out sorted by the length of the tag string, so siblings came
  back in name-length order: Chapter 5 replayed *Left* before *The Fork*. It
  follows the one ordering rule now, parent before child by construction.

- **A questline started on its own is recorded as having been entered.** The
  entry registry is written per quest node, and a questline's own tag is not a
  node - so starting one wrote its running state and its started marker but no
  entry row, and *when was this questline entered* had no answer at all. Two
  things were wrong as a result: a prerequisite rule with a *Leaf (Entry)*
  condition on a questline tag could never satisfy, and separately-started
  questlines had no recorded start time to be listed by, so they came back from a
  save in alphabetical order. Both come from the same missing row, and both are
  fixed by writing it.

- **A prerequisite rule whose condition is a fact now retracts when that fact
  goes away.** Rules woke on a fact being added and not on one being removed, so
  a rule was effectively a one-way claim: once published it stayed published
  even after the thing it asserted stopped being true, and a *NOT* of a fact
  never re-published once the fact arrived. A rule is a standing claim about the
  present, so a leaf going away has to re-open the question exactly as one
  arriving does. Path, resolution, and entry conditions are append-only and have
  no removal to hear, so they behave as before.

- **The Prerequisite Examiner finds a rule written in a sibling container.** A
  rule read inside one Quest container is commonly written inside another, which
  is neither the graph the examiner was handed nor a different asset - so that
  case fell through to a registry scan, or missed entirely when the container's
  *Entry* sat inside a container of its own. The search now covers the local
  graph first and then the whole asset it belongs to, so a match in the graph
  you opened still wins and the result does not depend on the order containers
  happen to be visited.

- **Compiling no longer touches the generated ini files when nothing changed.**
  The compiled tag and display files are regenerated at editor startup and on
  every compile, and rewriting identical bytes still moves the timestamp - which
  is all source control needs to report them as modified. They are written only
  on a real change now, so a clean tree stays clean.

### QuickStart

- **The quest sidebar stops at the bottom of the screen.** Its size box had a
  width but no height limit, so a long enough list ran off the edge. It now caps
  its height and lets the scroll box inside it do the rest, while still sitting
  short when only a step or two is live.

- **Chapter 11's steps are named for the lesson, not the lock-in.** The step
  that sends you back to Chapter 11 is *Catch-up Events* and the one held by the
  archivist is *Watch Givers and Triggers*, so the sidebar reads as a table of
  contents for the room. The beat that sends you to Chapter 5 now says what a
  lock-in does underneath: the screen drops the channel it was on, subscribes
  to the new one, and receives what already fired there as catch-up.

### Documentation

- **The QuickStart walkthrough is finished.** `Docs/QuickStart/` holds an index,
  *Before You Start* - the three central ideas the rooms teach together,
  controls, the HUD, what the green and red buttons publish, the three layers
  every room is built from, and the live instruments to keep open while you play
  - and a chapter for each room: Basic Trigger, Rewards, Basic Giver, Sequential
  Steps, Named Outcomes, Blocking, Prerequisites, Linked Questlines, Activation
  Groups, Prerequisite Rules, and Observers.

  The first seven are the pieces of one progression, closing on a room where a
  data-driven game system runs the scenarios without owning the quest. The rest
  reach across boundaries: one authored questline running twice at once with
  separate progress, a published tag that activates, a published tag that gates,
  and finally the component that has been showing you all of it.

  Every chapter is written from the source and illustrated, in the same shape:
  what happened in the room, what is in the graph, which facts and events landed
  in which order, the gotchas the room's design steers you around, experiments
  to try, and what the chapter added to the picture of the Step node and its
  Objective - the one thing the eleven rooms are meant to leave you with. The
  root README's Quick Start points at it.

  It closes on **The Step node, assembled**, which is those eleven sections put
  back together in the order a Step is configured rather than the order the rooms
  taught them - identity, completion, being started, being gated, being blocked
  and torn down, talking to the Objective, narration. It ends with the seven
  things a Step can do that no room demonstrates, each with what it is for and
  where it is documented, because a tutorial that reached for every field would
  have taught less.

- **The walkthrough says to play the whole tutorial before reading any of it.**
  It already assumed you had played a room before reading its chapter; the index
  and *Before You Start* now ask for all eleven in sequence first, following the
  onscreen prompts, and frame the walkthrough as a second pass over rooms you
  have already seen work.

- **The README's Quick Start plays before it builds.** It sends a newcomer to
  the tutorial first, then to the graphs behind the rooms, and only then to
  building a first progression - with a table of what each of the eleven
  chapters teaches.

- **The Facts Panel is named for what it is.** Three places in the README
  described a "World State Facts" panel. The panel is *Facts Panel*, under
  Developer Tools > Debug, and it hosts two selectable views: *World State*,
  every asserted fact, and *Quest State*, the resolutions, entries, and
  prerequisite status behind them. The README now also says which plugin
  provides which: SimpleCore ships the panel and the World State view, and
  SimpleQuest registers Quest State into it.

- **The Grant Once modifier's header says what it does.** It described hiding
  a collected reward's advertisement; since 0.8.1 the preview comes back
  marked *Already collected* and the UI decides how to show it.

---

## [0.8.1] — 2026-09-13 — Conditions, Endings, and Eleven Chapters

A flurry of changes to several systems and features, all driven by hands-on work
authoring the eleven chapters of the QuickStart tutorial progression.

An Objective's life got a defined ending. Work placed after a completion is now
a supported pattern with a boundary rather than something that silently reached
nobody, a Step resolves once per activation and says so if you ask twice, and a
questline's Deactivated wire finally does what it says instead of compiling into
an activation route. The structs that describe an activation also got named for
what they are.

Rewards learned to say no, and advertisements learned to say why. A reward can
now fire on a first completion only, pay across a range of runs, require
something to be true, or scale by a number you author - none of which needed a
new reward class. An advertisement no longer hides what it cannot grant: every
reward comes back, and an unavailable one carries the reason, so a journal can
show "50 XP - already collected" rather than showing nothing at all. And asking
what a quest pays became one question, where six answered it in pieces and each
expected you to know where the reward had been authored.

Asking where a quest stands is one question too. Get Quest Phase answers from
the same derivation catch-up replays from, so a Blueprint asking directly and an
observer arriving late can no longer disagree; a node's children can be listed;
and every timestamp the framework records is on a play clock that survives level
changes and saved games. Underneath, the relations between a placed questline's
spellings are known before anything starts, which closed the last of the
late-observer duplicates.

And the QuickStart is finished. Eleven chapters, each carrying narrative beats
for the player and comments for the author, with a Rewards chapter second and
the last four built in this release: linked questlines placed twice, activation
groups under a bridge, prerequisite rules and a power switch, and Observers -
where an archive console shows the player what every tell in the previous ten
had been hearing all along. Building them found a fair share of the fixes
below; the written on-ramp starts from here.

### Added

- **A reward can pay once and never again.** Attach **Grant Once** to a reward
  and it fires on a first completion only. Replaying the content - a chapter
  select, a Resettable Replay step, a second run through a questline - no longer
  pays it again. It counts the quest's own resolution history rather than
  recording anything of its own, so there is no second bookkeeping to drift out
  of step with the first, and it works on any reward regardless of what it
  grants.

  - **Its advertisement says so rather than vanishing.** A collected reward
  still comes back from an advertisement query, marked "Already collected" -
  see the blocker change below.

- **A reward can pay on some runs and not others.** **Require Completion
  Count** takes a first and last completion, so a reward can start paying on the
  third run, stop after the fifth, or cover any range between. Grant Once is
  this with both bounds at one, and stays its own class because that case wants
  no configuration and reads instantly in the picker.

- **A reward can require something to be true.** **Require Fact** drops a grant
  unless a world state fact holds - guild membership, a difficulty flag, a story
  beat reached. The condition is written in the same fact vocabulary
  prerequisites already use, so gating a *reward* asks nothing new of anyone who
  has gated a *step*. Facts are counted rather than boolean, so **Minimum Count**
  asks "at least this many" and the default of 1 is the plain has-it-or-not case;
  **Require Absent** inverts the test.

  - **It describes the present, and for gating on quest progress you want
  Require Completion Count instead.** A fact gate reports whether the condition
  holds right now, which is exactly right for a fact a completion does not
  touch. It cannot predict what a completion will do to an arbitrary world fact,
  so gating on a fact that completions themselves advance describes a state one
  completion behind. Doing that warns and names the modifier to use.

- **A reward can be scaled by a number you choose.** **Scale Amount** multiplies
  by an authored constant - a double-XP event, a harder difficulty paying more,
  one placement of a shared questline worth less than another. Its companion
  Scale By Recipient reads its factor off the recipient through an interface;
  there was no way to simply say ×1.5 until now.

- **An advertised reward can be traced back to what pays it.** Previews carry
  **Source Tag** - the completion they were resolved from - so a list drawn from
  both a graph's reward nodes and a questline's own rewards can still be told
  apart.

- **An advertised reward and the payout that arrives can be matched up.** Both
  now carry **Reward Guid**, identifying which reward produced them. A journal
  that showed "50 XP" can flash the line that just paid out instead of guessing
  from a type and a number two different rewards could both produce. It also
  gives a preview a stable identity it never had: advertised values are computed
  live, so a UI re-queries constantly, and two 50-XP rewards used to be
  indistinguishable from one reward recomputed.

- **A completion can stop another node.** Wire a Step or Quest's outcome pin to
  another node's Deactivate input, and resolving on that outcome deactivates the
  target - take the left path, close the right one. It is per-outcome, so each
  path can close something different, and the Any Outcome pin closes on every
  completion. The editor has always allowed that wire; the compiler discarded
  it, so it looked authored and did nothing.

- **Observe Quest Lifecycle exposes Activation Failed and Progress Refused.**
  The observer component has always published both; the Blueprint async node
  omitted them, so the same two refusals were reachable from a component and
  invisible from a node. Anything that can be observed one way can now be
  observed the other.

- **Where a quest is right now is one question.** **Get Quest Phase** returns a
  single phase - Not Reached, Activated, Started, Deactivated, Completed - plus
  the facts that coexist with a phase rather than replace it: whether it is
  enabled, blocked, has ever started, has ever resolved, and its latest outcome.
  Until now a status line meant composing Is Quest Live, Is Quest Completed and
  Is Quest Pending Giver by hand with a precedence you invented, and every UI
  invented a slightly different one. The phase names follow the lifecycle
  events, and precedence goes by what is current: a repeatable quest running
  again reads Started, with its earlier completion reported alongside.

  - **Catch-up replays from the same read.** A late observer is caught up by
  the same derivation, so a status built from this and one built from events
  cannot disagree.

- **A node's children can be listed.** **Get Child Quest Tags** returns the
  known quest tags one level below a tag - a container's steps, a questline's
  top-level nodes, a placed questline's inner content - one per node, in the
  placement's own spelling, whether or not a child has ever been reached. A
  journal can show a "never reached" row without splitting tag strings to find
  it. Given an inner asset's own tag, it lists the children of every placement
  of that asset. Order is alphabetical for now; an authored order is a separate
  item.

- **Every recorded timestamp is on a persisted play clock.** **Get Quest Time**
  is seconds of play: it does not advance while the game is paused, it carries
  across a level change, and a loaded save continues from where it left off.
  Resolution, entry and refusal records, registration times and advancement
  holds all stamp in this domain now, where before they used the world's own
  clock - which restarts on every level load and every save, so a restored
  history held two clocks that could not be compared and "how long ago" was
  unanswerable across a load. Wall-clock time is deliberately not part of it:
  idling in a menu is not play. Saves from before this restart the clock at
  zero, which leaves their old stamps as incomparable as they already were.

### Changed

- **An advertisement never hides a reward for being unavailable.** A modifier
  that would drop the grant used to remove the reward from "do this, get this"
  entirely, so a player saw nothing and had no way to know the reward existed.
  Every possible reward now comes back, and an unavailable one carries
  **Blockers** saying why - "Already collected", "Requires Guild membership",
  "Available on run 3". Whether to grey it, filter it out or render the reason
  is a presentation decision, and it belongs to your UI rather than to us.

  - Each blocker carries a **tag** under `SimpleQuest.RewardBlocker` alongside
  its text, so a UI branches on the kind for an icon or a color instead of
  parsing prose. Write a modifier of your own and it adds its own tags there.
  More than one modifier can block the same reward, so it is a list.

  - **This also removed a class of bug rather than just a limitation.** Deciding
  *whether* to show a reward meant answering "would this be granted if the
  completion happened now" - a prediction, and modifiers were getting it wrong
  by one completion in both directions. Describing what currently blocks a
  reward needs no prediction at all.

- **A reward modifier's preview hook changed shape twice over.** `ModifyPreview`
  now takes an activation context instead of a bare actor - the same shape
  `ModifyGrant` receives, so whatever a modifier can branch on while granting it
  can branch on while advertising - and it returns nothing, marking the preview
  through `AddBlocker` rather than reporting a hide-or-show verdict.
  `ModifyGrant` still returns a verdict, because a grant is a decision and an
  advertisement is a description. **This is a breaking change if you subclassed
  a modifier**; the viewer is on the context as `Instigator`, and anywhere the
  old body returned `false` now adds a blocker.

- **Asking what something pays is one question now.** `Get Advertised Rewards`
  takes any tag - a step, a container, a linked placement, or a questline - and
  returns everything that completion pays, keyed by outcome. Rewards used to
  live in two channels a caller had to choose between: those wired into a graph,
  and a questline's own completion rewards. Choosing wrongly returned an empty
  result rather than an error, and choosing rightly required knowing whether a
  tag named a node or an asset. That distinction is an authoring detail and it
  is no longer yours to track.

  - **Any Outcome is a key of its own** in the returned map, rather than being
  folded into each named outcome. Completing with a given outcome pays that
  outcome's list *plus* the Any Outcome list, which is exactly how delivery
  grants them - so unioning those two is a real total, while summing the whole
  map is a number nobody receives.

  - **Four functions are deprecated and removed in 0.9**:
  `Get Advertised Rewards For Any Outcome`, `Get All Advertised Rewards By
  Outcome`, `Get Questline Rewards`, and `Get Questline Rewards From Asset`.
  Each names its replacement when you compile against it. All four still work
  until then.

- **`Get Advertised Rewards From Asset` returns a map instead of an array**, the
  same outcome-keyed shape the live query returns, and it reads both channels.
  **This breaks Blueprints calling it** - deliberately, on a pin type mismatch,
  so the change is impossible to miss rather than quietly handing back a
  different shape.

- **`Get Advertised Rewards For Outcome` sees both channels.** Its name and
  signature are unchanged, but it now folds in questline-level rewards the same
  way the whole-map query does. Asking one outcome what it pays previously
  answered from graph-wired rewards alone.

- **The reference modifiers live one per file** under `Rewards/Modifiers/`,
  matching how the rewards themselves are organized. Update the include path if
  you referenced `Rewards/QuestRewardModifier.h` directly.

- **Work placed after a Complete Objective node now runs, and has a defined
  end.** Completing used to tear the Objective down on the spot, so a trailing
  `Publish Trigger Satisfied` or cleanup publish reached nobody - no error, no
  warning, just nothing. The Objective now stays live for the remainder of the
  completing frame and its Step releases it at the end of that frame. Anything
  arriving later warns and names the entry point rather than failing silently.

  - **A Step resolves once per activation.** A second `Complete Objective With
  Outcome` on the same activation is refused and logged; the first outcome
  sticks. Put mutually exclusive completions on separate branches.

  - **Completing with `Any Outcome` is refused.** It describes a pin that fires
  regardless of outcome, not an outcome a Step can end on - completing with it
  resolved the Step on a path nothing could match, so downstream prerequisites
  and outcome filters never fired while the routing still looked correct.

  - **Ordering after a completion is yours.** Publishing trigger-satisfied after
  completing means a watching Trigger hears Deactivated before Satisfied. That
  is visible and accountable-for, so it is allowed rather than forbidden.

- **Three framework-stamped fields are no longer writable from Blueprint.**
  `OriginatingEventID`, `Provenance` and `IncomingOutcomeTag` were documented as
  framework-owned but exposed as Make-node inputs and details-panel fields.
  `OriginatingEventID` in particular feeds the wrapper-boundary deduplication
  gate, where a hand-authored duplicate would silently suppress a legitimate
  completion. All three stay readable on Break nodes and in the details panel.
  `OriginTag` and `OriginChain` remain writable - both have real caller-side
  entry points.

- **`FQuestObjectiveActivationContext` is now `FQuestObjectiveActivationParams`,
  and `FQuestObjectiveRuntimeContext::IncomingContext` is `IncomingParams`.**
  The type is an argument list handed forward to the next activation, not a
  description of circumstances like the Trigger and Runtime contexts - and it
  nested inside one under a Context-shaped name. Every call site already said
  Params. **Core redirects ship with the plugin**, so assets and Blueprints heal
  on load; C++ referring to the old names needs the rename.

- **The example materials and meshes moved up out of the QuickStart folder.**
  The prototype grid, the button and door materials, the fade material the
  trigger auras use, and the basic shapes now live under the plugin's own
  `Content/Materials` and `Content/Meshes` rather than `Content/QuickStart/…`,
  since nothing about them is specific to the tutorial. References inside the
  plugin were fixed up on the move; a project that pointed at the old QuickStart
  paths directly will need to repoint. The fade material also gained an emissive
  term so auras stay readable in a dark room.

### Fixes

- **Three ensures no longer fire on editor startup.** The advancement-hold
  tests declared their fixture tags natively from the editor module, and a
  native gameplay tag has to be declared from a runtime module - client and
  server tag tables must match, and an editor-only module ships to neither. Each
  ensure paid for a stack walk and a crash-report submission, so this was costing
  roughly nine seconds of every editor start. The tests moved to the runtime
  module, where the tags are legal in a development build and compile away
  entirely in a shipping one, so nothing new reaches your tag table.

- **Questline-level rewards can reference Reward Sets.** An outcome's rewards
  could always be a mix of inline rewards and shared sets, and the compiler has
  always flattened both - but the questline's Rewards panel only ever showed the
  inline half, so a set was unreachable there unless you routed it through a
  Grant Rewards node instead. Sets are listed above the inline rewards, because
  that is the order they grant in.

- **Questline-level Reward Sets now survive an export.** The export wrote an
  outcome's inline rewards as rows of their own but had nowhere to put the
  sets it referenced, so an outcome that granted only sets exported as nothing
  at all and came back from an import with no rewards - the round-trip check
  reports it, but only if you ran one. Each outcome's reward set is now a row of
  its own, carrying its referenced sets, with its inline rewards as child rows
  beneath it. Exports written before this change still import; their inline
  questline rewards are read under the older key spelling.

- **A Step's Config Asset could not be set from the graph editor.** The runtime
  Step, the objective's authored config and the documentation all described
  the slot, but the Step node never exposed it and the compiler never copied
  it, so an objective's `Config Asset` was always empty. The node has the field
  now, filtered to Objective Config assets, and names the chosen asset when
  expanded.

- **The round-trip check compared nothing under the JSON format.** Its authored
  comparison only ever read `.tsv` files, so with JSON as the project's format
  it found no files, said so, and reported a failure that had nothing to do
  with the questline. It reads whatever format the export wrote, and both
  `SimpleQuest.RoundTrip` and `SimpleQuest.RoundTripCompare` accept
  `--format=<name>` the way the export and import commands do.

- **Breaking a wire in a questline graph is undoable.** It never was: the
  engine's base schema opens no transaction around a break and neither does the
  graph editor that calls it - every engine schema opens its own in the override,
  and ours did not. Single links, a pin's links and a node's links each undo as
  one step now.

- **A trigger no longer refuses a step it has only just activated.** A trigger
  watching several steps evaluated them one at a time as it fired, so when
  completing a live step activated the next one in the same instant, the fire
  reached that successor too and was refused for an action the player took
  before the step existed - a spurious PROGRESS REFUSED, or a wrong-outcome
  refusal, on every advance. Every watched step's fate is decided against the
  state at the moment of the fire, and only then is anything published.

- **Nodes with no authored display name no longer warn on every catch-up.** A
  broad subscription catches up on every known node at startup, and the display
  lookup for each was made before the framework had checked whether the node had
  anything to replay; a node authored without a display payload - which has no
  record by design - then logged "unregistered, or the compile missed it," once
  per node per subscriber. The phase is read first now, a never-reached node is
  skipped before any lookup, and a known tag with no record is quiet. The
  warning is reserved for a tag the framework does not know at all, which is
  the case it was written for.

- **Importing a Generic reward with no payload set warned about a missing
  row.** An unset payload is exported as no row on purpose, and an export
  written before payloads became rows of their own carries it as a cell
  instead; the import treated both as a row that should have been there and
  warned on every one. The value was never wrong, only the warning. Two tests
  now hold the import to silence on both shapes.

- **A questline with no Questline ID had no runtime identity of its own.** The
  field is documented as optional, falling back to the asset name - but three
  places rebuilt the questline's identity tag by hand without that fallback,
  composing a tag that did not exist. Such a questline wrote no `Live` or
  `Started` fact under its own tag, published no asset-level Activated event,
  and answered its display name with nothing, so anything bound to the questline
  itself rather than to a node inside it heard and saw nothing. The guard that
  stops `Start Questline` re-running over restored progress reads the same tag
  and fails open, though steps refuse re-entry independently, so completed
  progress was not lost.

  - **The compiler stamps that identity now**, and every consumer reads it
  rather than rebuilding it. Turning an ID into a tag segment involves
  sanitizing that exists only in the editor, so runtime code could never have
  reproduced the composition correctly - it had to be recorded at compile time
  rather than recomputed at every call site.

- **A reward wired to both an outcome pin and Any Outcome paid twice.** Both
  routes fire on a completion, and each activated whatever it reached without
  checking whether the other already had. One arrival per destination per
  completion now.

- **Advertised rewards came back empty for a node that plainly had them.**
  Rewards on the Any Outcome pin were merged into named outcomes and never
  reported on their own, so a node whose only rewards were any-outcome answered
  with nothing at all.

- **Asking for Any Outcome rewards by name returned them twice**, once from the
  outcome you asked for and again from the flag that includes them.

- **Compiling refuses a node that reaches one questline end node from both a
  named outcome pin and Any Outcome.** Any Outcome already fires on every
  completion, so the pair overlaps and the questline would resolve twice for a
  single completion - paying its rewards twice and recording two resolutions,
  which makes grant-once rewards and anything counting completions read wrong.
  The graph editor has always refused to draw this; the compiler refuses it now
  as well, because an imported bundle is not drawn.

- **Step nodes say "Triggers"** where they said "Targets", matching what the
  component has been called since the trigger and observer split.

- **A questline's Deactivated wire had no effect.** Wiring the Start node's
  Deactivated pin to a Step's Deactivate input compiled into an *entry* route
  instead of a deactivation route, so deactivating the questline left everything
  inside it running. The wire read as broken rather than absent - anyone who
  authored one got silence. It works now for all three boundary kinds: inline
  Quest containers, Linked Questline placements, and a graph's own Start node.
  The cascade travels transitively, including through an already-completed
  linked questline into the chapter beyond it.

- **Deactivation fired once per enclosing container instead of once.** A Step's
  deactivation reached the manager's handler through its own subscription and
  again through every ancestor container's, because the subscription accepted
  descendant channels. Each extra delivery re-ran the *Step's* work, so a
  Deactivated-to-Activate wire activated its target once per nesting level -
  publishing a spurious activation-refused event each time.

- **Cancelling an observer mid-catch-up did not stop it.** `Observe Quest
  Lifecycle` replays existing state when it starts; calling `Cancel` from a
  handler on one of those pins unsubscribed the node but the replay kept firing
  the remaining pins. Worst on a subscription bound to a parent tag, where the
  replay covers every descendant. The observer component had the same shape with
  `Remove Observed Tag`.

- **Right-clicking a tag in an inline picker crashed the editor.** Opening the
  tag picker on a graph node and right-clicking an entry brought down the
  session ("Window Creation Failed"). The selection rebuilt the node's widgets
  synchronously, destroying the window the context menu was about to parent
  itself to. Seven pickers were affected.

- **A step inside a nested questline listed none of the triggers watching it.**
  A node reports the level actors observing it, including the ones that reach it
  through an outer questline placing its asset. That lookup only considered
  questlines referencing the node's own asset *directly*, so an asset placed two
  or more levels down - a chapter linking a routine that links a shared sequence -
  reported nothing at all, because the tag its actors actually subscribe to
  belongs to the questline at the top of the chain. The lookup now follows the
  chain however deep it runs. Givers were affected the same way, as were Quest
  and Linked Questline nodes.

- **A questline started on its own stayed "running" after it finished.** Starting
  a questline as a graph - a **Start Questline** node, or the Blueprint call -
  marks the questline itself Live, and nothing ever cleared it. It completed with
  both Completed and Live asserted at once, so "is this questline running?" had no
  correct answer, and it refused to start again. Its Live state is now derived from
  its own steps the way a container's always has been, so it clears when the last
  one finishes - and stays set when a questline resolves one ending while other
  branches are still running.

- **Replaying a container left its untouched branches remembering the last run.**
  A replayable quest clears its per-run record when it starts again, and each
  thing inside it did the same as the replay reached it - so anything the replay
  had not reached *yet* still carried the previous run's result. Content that is
  activated from outside the graph, a room controller starting each scenario in
  turn, is never reached by the replay at all. A gate across three such scenarios
  saw two already satisfied on the first beat of the second run and resolved the
  whole chapter. A container's replay now clears every descendant up front; anything
  genuinely still running keeps its state.

- **A questline placed inside another announced its ending twice.** Subscribe at a
  broad tag and you are promised one delivery per thing that happens - that is
  what makes a HUD possible without naming every quest it might show. A placed
  questline broke it: its completion went out as two separate publishes, one from
  the placement and one from the questline asset, and while the bus removes
  duplicate channels *within* a publish it cannot know that two publishes describe
  one event. Anything listening broadly saw every chapter finish twice. The two
  are now channels of a single publish, so the guarantee holds for questlines the
  way it already held for everything else.

  - **What a questline-tag subscriber receives changed with it.** An embedded
  questline's ending now arrives with the placement's context rather than a bare
  identity payload - more information, and the same shape every other
  multi-perspective event already had.

- **An embedded questline's own identity carried no lifecycle state.** A questline
  placed inside another one reported `Completed` when it finished but never
  `Started` or `Live` while it ran, so anything watching the questline by its own
  name saw a completion for something it never saw begin. A placement now writes
  its inner questline's state alongside its own, and because facts are counted,
  the number tells you how many copies are running: one route placed twice reads
  2 while both are live, 1 when the first finishes, 0 when the last does.

- **A questline's outcome could not be read back by path.** Steps record which
  path they resolved through; questlines recorded only *that* they finished. The
  outcome was dropped on the way into the record, and the matching world state
  fact was neither written nor registered, so a prerequisite could ask a step
  which way it went but never ask the questline holding it. Both now land, and
  the compiler registers the fact tags they need - if a questline has been
  answering that question with silence, recompile it.

- **Start Questline fired once per session.** A questline that had already begun
  refused a second start, which is what keeps a fresh start from trampling a
  restored save - but it made no exception for content meant to be replayed. A
  chapter select, or anything else that reruns a questline containing a **Start
  Questline** node, silently stopped starting it after the first run. A questline
  marked **Resettable Replay** now restarts, unless it is currently running.

- **The Group Examiner could not see a hierarchical pair.** An activation group
  subscribes to its own channel *and* every channel beneath it, so an Exit on
  `Group.Alpha` hears an Entry publishing on `Group.Alpha.Beta`. The examiner
  matched on exact tag equality instead, so pinning the parent tag reported zero
  setters while a sender was live one asset away - the one tool whose job is
  showing a connection that has no wire, blind to the case that makes nested
  group tags worth using. Matching now follows delivery: a setter is listed if it
  publishes on the examined tag or any tag beneath it, a getter if it subscribes
  on that tag or any tag above it, and an endpoint reached through the hierarchy
  names the tag it actually carries so it stays distinguishable from one sitting
  on the tag you pinned.

- **Catch-up replayed a previous run over the current one.** A late observer is
  told a quest's state as a short replay of lifecycle events. That replay was
  built from every fact on the tag, including the append-only ones an earlier
  run left behind, so a quest offered again at a giver after an earlier run
  replayed that run's STARTED - reading as live while it was still waiting - and
  a repeatable quest running again replayed its earlier COMPLETED, reading as
  finished while it ran. Replay now describes the current run only; the earlier
  completion is still on the record and on the phase, where a consumer that
  wants history can ask.

- **A broad observer arriving late reconstructed a placed node more than once.**
  Live delivery has long been deduplicated - one event, however many channels
  it answers to - but catch-up enumerated every spelling a node was known by and
  replayed each: a node inside a placed questline under both its placement tag
  and its inner asset's spelling, and, once a placement began carrying its inner
  questline's state, the questline under its own name as well. The visible case
  was a loaded save with a quest in progress listing it twice in the sidebar.
  Catch-up now walks nodes, not spellings.

  - **The relations are known before anything starts.** The registry learned
  which spellings belonged to which nodes only as each questline registered, so
  a save restored before its questlines came up - which is every restore - and a
  child listing asked before a questline started both saw spellings as separate
  nodes. Those relations are now read at startup from the questline assets
  themselves, and only from root assets: a questline that another one places
  never runs on its own, so its own compile's view is not the one that applies.
  **Compile All** once after updating so every asset carries them.

### QuickStart

- **The tutorial is eleven chapters and teaches rewards.** A Rewards chapter
  sits second, right after the first trigger, and the chapters that followed it
  shift down one. Chapter 1 is back to a single trigger and a single ending -
  it had accumulated activation groups, a second exit and two reward types from
  being used as a test bed, which is a poor first thing to read.

- **There is an experience bar and a gold readout.** Gold pays on every chapter
  completion and varies; experience pays once per chapter, so finishing all
  eleven fills the bar exactly and the level-up is the total crossing its
  threshold rather than a reward of its own. Grant Once is what makes that safe -
  replaying a chapter cannot grind the bar.

- **Saving and loading moved onto a Game Instance subsystem.** The sample used
  to route it through a custom Game Instance that reached into the character to
  read and write its fields. Anything with state to persist now implements a
  small interface and registers itself; the subsystem drives the flow and never
  learns what a pawn is. It is worth a read if you are wiring your own save,
  because it also shows where the quest snapshot has to sit relative to opening
  the level - the snapshot is applied *before* the level opens, so the world
  reconstructs itself on the reload.

  - A target registering while a restore is staged is handed its data on the
  spot, so a character calls in from BeginPlay without knowing whether it
  spawned into a fresh game or a restored one - the same catch-up behavior quest
  components already have.

- **The chapters teach, rather than only demonstrate.** All eleven carry
  narrative beats for the player and graph comments written for the author, so
  a chapter explains the concept it exhibits instead of leaving the graph to
  speak for itself.

- **Chapter 8 teaches linked questlines by placing one twice.** A patrol route is
  authored once and placed at both ends of the room, dispatched together by a
  single step so that both run at the same time. Clear one end, walk to the
  other, and its beacons are still lit and waiting - same route, separate
  progress, which is the thing a single placement cannot show. The chapter also
  covers what a placement does to the tags underneath it: the same authored step
  lands on a different tag in each placement, and the outcomes in the inner graph
  are the pins you wire from on the outer one.

- **Chapter 9 teaches activation groups with a bridge and a way under it.** The
  long way is four steps up and over. A second questline, started alongside the
  chapter and knowing nothing about it, has a route underneath - and finishing it
  publishes on a group tag that an Exit node in the chapter is listening to,
  which opens the far side of the bridge while the player is still in the
  tunnel. A new entry point into a graph that has already started, with no wire
  between the two. The chapter is also where the difference between a group and
  a prerequisite gets its clearest statement: a gate is polled when the player
  arrives at it; a group is told the moment the sender fires.

- **Chapter 10 teaches prerequisite rules with the oldest trope there is: turn on
  the power.** Two quests run side by side, each after a keycard. The terminal
  that opens the first keycard's door refuses - no power - and the refusal names
  what is missing. The switch is in the other quest. Throwing it writes one named
  condition, and everything that needs it reads it by that name: the lights, the
  locker, and a terminal across the facility, none of which know a switch exists.
  A condition authored once, true or false everywhere at the same instant - and
  from the reader's side, indistinguishable from a fact.

- **Chapter 11 teaches observers with a screen that shows what one hears.** An
  archive console in the last room carries a Quest Observer Component and a log
  of every event it receives: the event on the left, the node on the right, a
  time on every row it witnessed. A dial locks the screen onto any chapter, and
  locking onto one that finished an hour ago fills the page at once with rows
  marked *catch-up* - the framework hands a late subscriber the current state,
  not a replay of the past. The room then runs the vocabulary in order: an
  archivist who refuses a request until a barrier is cleared, so the screen
  shows ACTIVATED, then GIVE BLOCKED in amber, then GIVE ENABLED, then STARTED;
  and a return to the chapter's own page at the end, where the amber rows are
  gone - transient events leave no state behind, so there is nothing to catch
  up. Every node's current state is bright and what it moved past is grey,
  which is the phase query drawn as a log. It is also the reveal: the door
  panel, the sconce, the buttons and the sidebar were observers all along.

- **`OBJ_InteractWithTarget` is an annotated reference for writing an
  Objective.** It walks the basic flow - receive a trigger event, notify the
  trigger it was counted, complete on an outcome - and carries the surrounding
  surface an author needs but would otherwise have to find: the events that
  refuse or report progress, what the Authored Config and Runtime Context each
  carry, and how to declare an outcome dynamically at runtime. The unwired nodes
  are deliberate; they are the palette, kept beside the flow that uses them.

---

## [0.8.0] — 2026-08-27 — Composition and Control

Three things that were out of reach before: pausing quest advancement while
something plays out, driving the data resolver without a console command, and
composing rewards - defining a bundle once, including one bundle inside another,
and transforming what a reward grants without writing a new class for it.

### Added

- **The data resolver is drivable from your own code.** Exporting a questline,
  importing one, planning an in-place import and applying it are all on
  `ISimpleQuestEditorModule` now. Previously the only entry points were console
  commands, so an external tool could deserialize a plan but never produce one.
  Driving the resolver meant issuing a command and reading the log to find out
  whether it had worked. Everything here returns what happened instead of
  merely narrating it in the log.

  - **Nothing here touches disk.** Export hands back each file's name paired
    with its text - `edges.tsv` and the TSV itself - and import takes the same
    shape. These used to read and write a folder, so a tool that only wanted the
    data still had to stage it somewhere and clean up afterward. Now it can
    export a questline, change a value in memory, and apply it with no temporary
    directory ever existing. If you *do* want folders, the helpers for that moved
    to `Resolver/QuestDataFormatIO.h`.

  - ***Apply* refuses data the plan was not built from.** A plan carries a
    fingerprint of the files it was built from, and applying different ones is
    refused rather than performed. In-memory data has no source to re-read, so the
    caller passing the same files twice is the only thing making the second run
    match the first - this makes that checkable instead of assumed.

  - ***Import* creates; it will not overwrite.** `ImportQuestline` builds a new
    questline asset and refuses if one already exists at that path. Updating an
    existing questline is what plan and apply are for.

- **Quest advancement can be held and released.** A questline normally advances
  the instant a step completes - the next step activates, prerequisites resolve,
  and anything waiting on that completion proceeds. That leaves nowhere to put an
  outro line, a reward popup, or a beat of silence, because the gap between
  "finished" and "what's next" is zero. `Hold Quest Advancement` makes that gap
  addressable: place a hold when a step completes, play whatever should play, then
  hand the handle it returned to `Release Quest Advancement` when you're done.
  Releasing a handle twice is harmless. `Is Quest Advancement Held` and
  `Get Active Hold Reasons` answer what is currently pausing what.

  - **Place the hold no later than the completion event itself**, and never in
  anything that event schedules. Earlier is fine; later is too late. The hold
  has to exist before the cascade activates the next node, and both happen in
  the same synchronous call: a Delay, a timer or an async callback all return
  control first, and by then the next node is already live. The usual shape is
  hold on the completion event, start the audio, release in the audio's finished
  callback - the hold is what makes that second yield safe. In a networked game
  this is **server-side**: a client sees a completion only after the server has
  already advanced past it, so client-driven pacing has to request the hold
  ahead of the transition rather than reacting to it.

  - A hold names **the node whose downstream flow pauses**, not a node to freeze.
  Holding a step doesn't stop the player finishing that step - it stops what comes
  next. So game code reacting to a completion holds the thing that just finished,
  without needing to know what comes next or being broken when someone rewires
  the graph. Holding a container holds everything inside it, and holding
  a questline's own tag holds the questline.

  - Holds compose: an audio hold and a cutscene hold don't cancel each other, and
  advancement resumes when the last one clears. Each carries a Reason, which the
  log and the debug overlay name - a pause nobody releases is otherwise
  impossible to diagnose. Holds are session state, never saved: capturing a save
  releases them first, so a save taken mid-pause restores a running game rather
  than a stuck one.

  - **A hold nobody releases eventually says so.** One active longer than
  **Abandoned Hold Warning** - Project Settings, Plugins, Simple Quest,
  Diagnostics; five minutes by default, zero to disable - logs a warning naming
  its Reason, once rather than repeatedly. It never releases
  anything: a HUD widget torn down while still holding would otherwise stall a
  questline silently and forever, and auto-releasing would hide that behind a
  game that mostly works. Measured in world time, so a paused game doesn't
  accrue toward it.

  - Prerequisites treat a held quest as **unreadable rather than unmet**, which is
  the distinction that makes `OR` behave. A step requiring "A or B" with A held
  and B genuinely satisfied still proceeds, because B never needed anything from
  A. A step requiring A alone waits. Quests blocked this way report
  `HeldForAdvancement` rather than `PrereqUnmet`, because the two mean opposite
  things to a player - one says go do something, the other says it's done, wait.

  - Holds pause advancement; they don't refuse the player. Preventing a quest from
  being started or progressed at all is still `Set Quest Blocked`.

  - Thanks to **Buckley603**, who provided the prototype this was built from, and
  who also demonstrated the console-command shortfall that the resolver work above
  addresses.

- **Reward sets can be defined once and referenced from many places.** A Reward
  Set data asset holds a reward composition - the same inline-configured rewards
  a Grant Rewards node holds - and both a Grant Rewards node and a questline's
  per-outcome rewards can reference one. Previously the only way to grant the
  same bundle in ten quests was to author it ten times, and changing it meant
  editing ten graphs.

  - **A set can include other sets.** Their contents flatten depth-first, ahead
  of the including set's own rewards, so a chapter bundle pulls in a shared base
  bundle instead of re-authoring it. A set that includes itself, directly or
  through a chain, is refused at compile with a warning naming the chain -
  while including the same set from two different branches is legal and grants
  it twice, because that is a choice rather than a mistake.

  - **Set contents come first, then the node's own rewards**, in the order
  listed - grant sequence is meaning, so it is fixed rather than incidental. A
  set is resolved when you compile, so the runtime never loads it, and **editing
  a shared set means recompiling the questlines that use it** - already true of
  every other authored change.

  - **A questline's data export names the set rather than describing it.** The
  rewards inside a referenced set are edited in the asset, in one place; rewards
  left inline on a node still export as they always have, so a node granting a
  shared bundle plus a unique item still carries the unique one in its data.

  - Thanks to **AproposRobin**, whose compositional-rewards proposal opened the
  design conversation this came out of - along with the reward modifiers and the
  Quest asset category below.

- **Rewards can be transformed without writing a new reward class.** A reward
  decides *what* to grant; a **modifier** changes it on the way out - scale by
  level, cap at a maximum, redirect the recipient, or drop the grant unless a
  condition holds. Modifiers are an instanced list on the reward itself, so a
  designer adds one to a single placement without touching code.

  - **Scaled loot is authorable now, and wasn't before.** A loot table computes
  its amounts internally, per rolled row, so there was no field to reach -
  scaling loot meant writing a fused class for it. A modifier applies to every
  grant a reward produces, so one modifier works on XP, currency, loot, and
  anything you write yourself.

  - **They apply in the order you list them**, stated rather than incidental,
  because scale-then-clamp and clamp-then-scale are different numbers. The
  second order is the one that surprises people: a cap of 100 followed by a
  doubling grants 200, because the cap was applied to a number that had not
  been scaled yet. Both are legitimate, so put the cap last if you mean it as a
  ceiling.

  - **They change what a reward advertises, not just what it grants.** A modifier
  runs on the "do this, get this" preview too, so a capped or scaled reward shows
  the number a player will actually receive rather than the number before the
  transform. A modifier can also hide a preview outright, which is what a
  drop-unless-condition one should do when its condition already fails - a
  promise that will not be kept is worse than no promise.

  - **A modifier declares the payload it operates on, and refuses visibly.**
  Clamping an amount is meaningful; clamping a "start the cutscene" payload is
  not, and a modifier that quietly did nothing would look exactly like one that
  worked. A mismatch names both types in the log and leaves the grant untouched.

  - **Blueprint-authorable, like rewards.** Subclass Quest Reward Amount
  Modifier, override Modify Amount, return a number - that is an entire
  modifier. Clamp Amount ships as a reference implementation.

  - **Amount Reward and Scale By Recipient replace Scaled Amount Reward**, which
  is now deprecated. That class fused a source with a transform, so it could
  only ever scale its own fixed amount - scaling a loot roll would have needed a
  second class nobody had written. The pair grants the same amounts and composes
  with anything: scale a loot table, or scale and then clamp, neither of which
  the fused class could do. **Existing ones keep working and warn once per node
  at compile time; the class is removed in 0.9.** One deliberate difference -
  where the old class advertised "0" when a scale rounded a reward away, the
  pair hides the advertisement instead of promising nothing.

- **SimpleQuest's assets have a browser category of their own.** Reward Set,
  Quest Loot Table, Quest Display Data, Quest Objective Config, Quest Import
  Mapping and Questline Graph now file under **Quest** instead of being spread
  across Gameplay and Miscellaneous, so create menus and filters find them in
  one place, colored by what each one is - a data asset reads as a data asset, a
  data table as a data table. The Questline Graph moved out of Gameplay to join
  them, which is worth knowing if you had muscle memory for where it lived.

- **A contribution policy.** `CONTRIBUTING.md` covers what's useful to send, how
  a contribution falls under the licensing terms, and the `Signed-off-by` line
  the project uses. It's a guideline rather than a contract.

### Changed

- **A format provider is handed files, not a folder.** `WriteBundle` used to
  receive a directory path and write into it; it now fills a
  `TMap<FString, FString>` of file name to file contents, and `ReadBundle` takes
  that map instead of scanning a directory. **This is a breaking change if you
  wrote a custom provider**, though a mechanical one - wherever the body built a
  path and wrote a file, it now adds an entry to the map. Serializing a bundle
  and putting bytes on disk became separate decisions, and a provider only makes
  the first; a caller that wants the second uses `WriteFilesToFolder` or
  `ReadFilesFromFolder` from `Resolver/QuestDataFormatIO.h`. Every in-tree caller
  does, so folder behavior is unchanged - it just is not the only option any
  more. The two shipped providers produce byte-identical output to before.

- **`FQuestlineGraphCompiler::HarvestQuestlineRewards` is no longer static**, so
  it can resolve reward-set references and report a failed load as a compile
  warning. Subclassing the compiler through `RegisterCompilerFactory` is
  unaffected.

- **Instanced struct properties export as their own rows rather than one opaque
  cell.** A Generic Reward's payload used to serialize as a single `(Amount=42)`
  literal inside the reward's row - readable, but not editable, because a
  spreadsheet cannot reach a value buried in a blob. It now gets a row of its
  own with a column per field, so reward amounts are cells you can retune across
  a whole corpus at once. **This changes the export format**, so files exported
  before this release describe payloads the old way.

  - **They still import, and re-exporting upgrades them.** The old form is read
  exactly as it always was, and the new form is written on the way out. So
  importing an old bundle and exporting it again is the entire migration - there
  is nothing to run and no flag to set.

- **A Quest Loot Table is a Data Table.** It was a data asset holding an array
  of rows, so loot could only be edited one row at a time in the details panel -
  no row editor, no CSV or JSON round-trip, and nothing the data resolver could
  see. Creating one now gives you a real table, with all three.

  - **Nothing breaks and nothing has to move yet.** The old data asset still
  loads and existing questlines keep working untouched. A Loot Table Reward now
  has two fields: **Loot Table**, which takes the new asset, and **Loot Table
  (legacy)**, holding whatever it pointed at before. The new one wins whenever
  it is set, so assigning it is the entire migration - there is no need to clear
  the old field first.

  - **Compiling tells you what is left.** A questline whose rewards still point
  at the old data asset warns on every compile, naming the node and the asset. A
  reward carrying both warns differently, because the legacy reference is then
  ignored rather than used.

  - **The data asset form is removed in 0.9** - the `UQuestLootTable` class, the
  legacy field, and the fallback that reads it. Re-author your rows as a Loot
  Table before then; the compile warnings are the checklist.

### Fixes

- **Compile warnings about questline-level rewards can be acted on.** Rewards
  keyed to a questline's outcomes belong to the asset rather than to any node, so
  their warnings had nothing to click and named only the outcome - which during a
  Compile All could mean any questline in the project. They now name the
  questline and open it.

- **Generated tag and display data drops questlines that no longer exist.** The
  files under your project's `Config/SimpleQuest` kept an entry for every
  questline that had ever compiled. Deleting an asset in the editor removed its
  entry, but deleting it any other way - a branch switch, a file removed by hand,
  a tool cleaning up - left it there permanently. Compile All now reconciles both
  files against the questlines that actually exist.

---

## [0.7.2] — 2026-08-21 — UE 5.8 Support and Honest Surfaces

SimpleQuest now runs on Unreal Engine 5.8 alongside 5.6 and 5.7.

The rest of this release is about surfaces that reported the wrong thing, which
is worse than reporting nothing because you act on it: graph debug tooling that
misread live quest state, a runtime defect that correcting it uncovered, a
compiler that claimed changes it had not made, and a compile button that never
knew whether it had anything to do.

### Added

- **Unreal Engine 5.8 is supported.** SimpleQuest and SimpleCore build and run
  on 5.8 alongside 5.6 and 5.7, with the full automation suite passing and the
  demo content and data resolver verified on it. The Electronic Nodes visual
  integration continues to activate automatically on 5.7+ when EN is installed.
  Plugins no longer declare a fixed `EngineVersion` - a single value can't
  describe a range of supported versions, and on a plugin built from source it
  mostly produced a startup prompt on newer engines. A minimum-version check at
  build time replaces it, so an unsupported engine reports what it needs instead
  of failing with unrelated compile errors.

- **Quests keep a history of refused attempts.** Interacting with a step whose
  prerequisites aren't met, or asking a giver for a quest it can't hand over,
  was already broadcast as an event - but an event only reaches whoever was
  subscribed at the moment it fired. Those refusals are now also recorded, and
  `Get Refusal History` returns them per quest with the reason and the time.
  A journal, a hint system, or a "you can't do that yet" prompt can ask what
  the player has been refused rather than having to be listening when it
  happened. The history is session-scoped and bounded, so it isn't carried in
  save games and a player who retries repeatedly can't grow it without limit.
- **A node pulses in the graph debug overlay when an attempt to advance it is
  refused.** Interacting with a step that isn't ready, or a give that can't
  proceed, flashes the node's lifecycle color and fades over about half a
  second. It pulses the lifecycle layer specifically, because a refusal is the
  absence of a state change - the pulse marks what *didn't* advance. A node
  holding no state yet flashes and fades to nothing, which is what the
  attempted transition did.
- **The graph debug overlay shows why a node can't proceed.** A node waiting on
  unsatisfied prerequisites, or explicitly blocked, now wears a ring outside its
  state color - drawn in the prerequisite wire's own color for a prerequisite
  gate, red for an explicit block. Because it's a second channel rather than a
  replacement color, a node that is running *and* gated reads as both, which the
  previous single-color treatment could not express: being blocked used to
  replace the node's lifecycle color entirely, hiding whether it was live,
  pending, or already complete. The ring also makes a prerequisite cleared by
  resettable replay visible the moment it clears, rather than when the node
  eventually runs again.

- **The compile button reports whether a compile is actually needed.** Opening a
  questline showed the status as unknown until you happened to compile it in that
  session, so the indicator told you nothing on the way in and there was no way
  to tell a questline that needed compiling from one that didn't. It now compares
  the questline's authoring graph - and, transitively, every questline it links -
  against what the compiled data was built from, and reads as up to date when
  they match. Editing anything the compiled data depends on, in this questline or
  in a linked one, returns it to unknown until you compile.

### Fixes

- **Compile All no longer crashes the editor when a questline can't be saved.**
  It saves each questline as it compiles, and a failed save brought the whole
  editor down rather than reporting the problem - so a questline still read-only
  because it hadn't been checked out of source control, or open in another
  program, or held by a second editor instance, ended the session. Compile All
  now reports which questlines could not be written and why, counts them as
  failures, and finishes the rest.
- **Compiling a questline no longer modifies assets it did not change.** A
  compile rewrote every questline it touched, whether or not anything about it
  had changed, so opening the editor and pressing Compile produced a dozen
  modified files in version control. A code-only commit could sweep content in
  alongside it, and the history could no longer tell you whether a questline had
  actually been edited. An adopter's first compile dirtied content they had never
  opened. Three separate causes, all fixed: compiled objects were named from a
  counter that kept advancing, so an unchanged questline produced differently
  named internals on every compile; the compile marked the asset as modified
  before it could know whether anything would change; and generated text was
  assigned a new localization key each time the asset was saved. Compiling an
  unchanged questline now produces byte-identical output and leaves the asset
  alone. Verified by an automation test that compiles twice and compares.
- **The generated display name file no longer changes on every compile.** Same
  underlying cause as above - display text was being re-keyed as it was written -
  so this file appeared in every diff regardless of whether any display name had
  been edited.
- **The Prerequisite Examiner reports live prerequisite state correctly.** Three
  cases were wrong, all from the same cause. A prerequisite wired from a step's
  Any Outcome pin showed no state at all. A questline opened on its own while it
  was actually running as part of a parent questline showed no state either. And
  a prerequisite cleared by resettable replay kept reading as satisfied, which is
  the case the panel exists to make visible. The panel now identifies a leaf the
  way the graph does - by its source node and the completion path it requires -
  instead of by the fact tag it happens to read, so the three resolve together.
- **The graph debug overlay no longer shows a node as completed while it is
  running again.** A node that has completed keeps that record permanently, and a
  container stays live across loop iterations, so a node on its second run
  asserts both at once. The overlay ranked completion above activity and painted
  it as done. Current activity now wins.
- **A container's Live state is readable from every tag perspective.** Quest and
  questline containers derive Live from their inner Steps, and that derived state
  was written to only one of the container's tag spellings - unlike every other
  lifecycle state, which is published across all of them. Querying whether a
  container was live through an asset-scoped alias returned false while it was
  running, and an observer bound on that perspective never saw it start. Most
  visible on a questline embedded in another as a linked node, where the
  embedded copy and the placement running it are spelled differently: the graph
  debug overlay showed such a container as completed and never as live, even
  while its inner Steps were active.

## [0.7.1] — 2026-08-17 — Clean-Install Fixes

A fix release for three things a clean install surfaces that a development
machine cannot: a build path that had never been compiled, a graph color that
only looked right locally, and a test coupled to one engine's log wording.

### Fixes

- **The editor module builds without Electronic Nodes installed.** The
  `WITH_ELECTRONIC_NODES` guard was defined only when the optional plugin was
  found, leaving it undefined rather than zero everywhere else - a warning on
  some engine versions and a hard error on others. A project without Electronic
  Nodes could fail to compile. The definition is now unconditional, and only its
  value varies with whether the plugin is present.
- **Prerequisite wires are distinct from activation wires on a fresh install.**
  The shipped default for the prerequisite wire color matched the activation
  wire color, so the two wire types - execution flow and gating contingency -
  rendered identically until the dashed-wire integration was active or the
  color was overridden locally.
- **A resolver test no longer depends on one engine's log formatting.** It
  asserted on the exact wording of a failed class lookup, which varies between
  engine versions; it now matches the stable portion.

## [0.7.0] — 2026-08-17 — The Data Resolver

Quest data has always lived inside the `.uasset` binary. That's fine while
you're authoring one questline in the graph editor, and increasingly awkward
after that: you can't diff a change, review one, bulk-edit a hundred rows,
generate content from a spreadsheet, or hand a designer's table to a build
pipeline. This release opens that up in **both** directions - a questline can
be written out as plain tables you can read, edit and version, and those tables
can be read back into a questline. Not as an export format to look at, but as a
working surface you can actually operate on.

The point isn't a file. It's that a questline stops being a thing only the
graph editor can change.

### Questlines out, questlines back in

- **Export a questline to readable tables.** You get one table per node kind
  plus a single relationship table, keyed stably so the same questline always
  writes the same rows. Diffable, reviewable, and legible without the editor
  open.
- **Import them back.** Round-tripping a questline through tables and back
  produces the same questline: the same nodes, the same wiring, the same
  configured rewards, including reward objects nested inside other data.
- **Reroute nodes stay out of your way.** Wiring routed through reroute knots
  is written as the relationship it *means*, not as the hops it takes, so
  tidying a graph's layout doesn't churn the data.
- **Nested objects keep their identity.** A reward inside a step is written under
  a stable identity of its own rather than its position in a list, with that
  position travelling alongside as ordinary data. Reorder two rewards and the
  export changes the two cells that say where they sit and nothing else - so two
  people adding a reward on separate branches merge into two rewards, instead of
  silently becoming one.

### Bring your own shape

Your data probably doesn't look like the framework's does, and shouldn't have to.

- **Map your columns to quest properties.** A reusable **Mapping** asset says
  which of your columns feed which node properties, which of your type values
  mean which kind of node, and which column carries your row keys. Your source
  keeps its own vocabulary; the Mapping does the translating.
- **Author the Mapping by picking, never typing.** Point it at a sample of your
  own data and every field is chosen from what's actually there, so a typo
  can't quietly mis-bind a column.
- **Express relationships as columns.** If your table says a step's `next` is
  `guard_post`, that's wiring - no separate edge table required. Name an
  outcome instead of a plain target and you get outcome branching straight from
  flat data.
- **Prerequisites from a column too.** `unlock_after`, `unlock_any` and
  `unlock_unless` columns build the same prerequisite gates you'd wire by hand.
- **Your keys come back.** Export through the same Mapping and you get *your*
  column names, *your* type values, and *your* row keys - a file you can diff
  against the one you started with.

### Your data can stay where it lives

- **A folder of tab-separated files, JSON, or an in-engine Data Table.** One
  unchanged Mapping reads all of them to the same result.
- **Split across files however suits you.** A source can be one table or many -
  by chapter, by author, by whatever boundary your team already has.
- **Write your own format.** The reader/writer interface and the data types it
  exchanges are public, so a studio can support an encoding the framework has 
  never heard of without forking anything, and can implement only the direction 
  it needs.

### Re-importing into a questline that already exists

The interesting case isn't building a questline from data once. It's the
tenth time, into a questline someone has since edited by hand.

- **See what would change before anything changes.** A re-import first produces
  a preview: which nodes would be updated and in which properties, what would be
  created, what the source no longer mentions, and how the wiring would differ.
  Nested values are named by path, so you see *`Rewards[0].Amount` 42 → 99*,
  not "something in this node changed."
- **Choose the format and the Mapping from the panel.** The preview reads whichever
  format you pick - the list is every provider registered with the plugin,
  including any that your own module adds - and applies an optional Mapping chosen
  the same way. Changing either re-previews immediately, so what you're looking at
  is always the reading you selected.
- **A source that can't be read says so, in the panel.** An unreadable folder, a
  refused Mapping or an incoherent source all report where you're looking rather
  than only in the log, naming the format that was actually tried - which isn't
  always the one the panel is set to, since a console import carries its own.
- **Nothing is written until you ask.** Previewing is the default; applying is a
  separate, deliberate step.
- **Decide what a blank cell means.** A column your source declares but leaves
  empty can either preserve whatever the questline currently holds or reset it
  to its default: per column, or as a default for the whole Mapping. A third
  setting refuses the import outright if a required value is missing.
- **Deleting is opt-in, and scoped.** Nodes your source no longer mentions are
  always *reported*; they're only removed if you ask. And a source that
  describes one part of a questline is never treated as speaking for the rest.
- **Match rows by a key of your choosing.** Writing into a Data Table, the row
  name belongs to you. Name a column in your Mapping and rows are matched on that
  value instead - so you can rename a row and the next import still recognizes
  it, rather than creating a duplicate beside it. A row whose *name* matches
  while its key doesn't is left alone: it's somebody else's.
- **The preview points at the graph.** Hover a row and the node it describes
  lights up; double-click and the editor goes there, opening a container's inner
  graph if that's where the node lives. Property rows behave as the node they
  belong to.
- **One undo takes it all back**, including created nodes, deleted nodes and
  nested reward values.

### Watching it work

- **Resolver output has its own log channel.** Export, import, column mapping
  and the re-import preview all report on `LogSimpleQuestResolver`, separate
  from quest activation and graph compilation. Turn it up when you want to see
  what an import did without everything else coming along for the ride.
- **Dial it from Project Settings.** *Plugins → Simple Quest → Logging →
  Resolver*, applied live without an editor restart.

### Check a whole corpus without opening the editor

If your quest data lives in files, the question worth answering on every commit
is whether it still applies cleanly to the assets it describes. That's the same
preview the panel shows, so it can run without a person in front of it.

- **Plan every questline in a folder tree, from the command line.** Point it at
  a directory and it finds each exported corpus, previews it against the
  questline that corpus names, and reports the lot. One editor start for the
  whole run, not one per questline.
- **Structured output, not scraped logs.** The run writes JSON: what each plan
  would create and change, what it refuses, what it warns about, and which
  questline and folder every result belongs to. Field names and ordering are
  stable, so two runs over unchanged data produce byte-identical files and a
  diff between commits is signal rather than noise.
- **An exit code your build can act on.** Nothing to report, findings, or the
  run itself failed. You choose whether a source merely *differing* from its
  asset fails the build or only one that genuinely can't be applied - the first
  is right when your files are the source of truth, the second when both ends
  get edited.
- **A corpus whose questline doesn't exist yet is validated, not failed.** Data
  authored before anyone builds the asset is an ordinary state: the source is
  read and checked on its own terms, and reported as such - which is a different
  answer from "the asset already matches."
- **A run that finds nothing to check refuses.** Pointing it at the wrong
  directory reports an error instead of a clean build.

### It refuses rather than guessing

- **A source it can't fully describe is refused, not partly applied.** If the
  preview couldn't make sense of the data, applying part of it would be acting
  on a description already known to be wrong.
- **Renaming a questline isn't a property write.** A questline's ID is its
  compiled tag namespace and changing it moves every tag the questline owns and
  breaks save data keyed on them. A re-import reports the difference and
  declines to make it.
- **Rebuilds are refused, not half-done.** A node whose kind changed, or that
  moved into a different container, can't be edited in place, so it's reported
  rather than partially updated.
- **Exports won't overwrite a folder they didn't write.** An export claims its
  destination and refuses one belonging to something else, so pointing it at the
  wrong directory costs you nothing. It also refuses to *convert* one: exporting
  in a different format than the folder already holds would delete every file the
  previous format wrote, so it stops and says so rather than doing it quietly.
- **An export folder says what it is.** Alongside claiming ownership, an export
  records which questline it came from, which format wrote it and which Mapping it
  was written through - so a folder arriving in someone else's checkout can be
  read back without anyone remembering how it was made. A folder you maintain
  yourself can carry that same description while declining to be overwritten.

### Keeping gameplay tags tidy

Renaming a quest node writes a gameplay tag redirect so existing content keeps
working. Those pile up, and nothing in the engine tells you when one has
outlived its purpose - or when one has quietly turned harmful.

- **Find out which redirects are still doing something.**
  `SimpleQuest.ScanTagRedirects` reads every package on disk and reports each
  redirect as retirable, still in use (naming the packages holding it), or
  *inverted*. `--prune` then deletes the retirable ones from your project
  config.
- **Inverted redirects are the ones worth knowing about.** Move a node into a
  container and back out again and you can be left with a redirect pointing
  *away* from a tag that is still live, toward one that no longer exists. Every
  reference to that node then resolves to an invalid tag: it still activates,
  but stops writing state facts and never registers for deactivation - silently.
  The engine never checks that a redirect's target exists, and a stale redirect
  actually suppresses the warning that would otherwise surface it. The scan
  names them, and tells you to delete the line rather than resave anything.
- **`SimpleCore.TraceAssetDirty`** logs a callstack whenever a matching package
  is marked dirty, by either of the two routes that can do it - so "why does
  this asset keep asking to be saved?" becomes a question you can answer.

### Fixes

- **An asset marked dirty after a tag rename now says why.** Loading an asset
  that holds a redirected tag marks it dirty so a save can persist the healed
  value - but it did so silently, and an asset that had *always* held that tag
  got marked too. The log now names the tag and the property that matched, which
  is the difference between one restart and an afternoon.
- **Questlines no longer carry a rename ledger nothing read.** Every compile
  recorded old tag names into the asset, for a deferred-propagation feature that
  was never built. They were dead weight, and they made it impossible to tell a
  tag still awaiting migration from a historical record of one that had already
  happened. Removed - assets shed the field on their next save.
- **Applying a re-import recompiles the questline.** An apply changed the graph but
  left the compiled model describing it as it was, so the runtime, the state
  subsystem and the tag registry all read stale data until something else
  triggered a compile. An apply that changes anything now recompiles the
  questline *and every questline linked to it* - a linked parent embeds the
  target's compiled data, so recompiling only the target would fix one asset and
  leave its neighbours describing nodes that no longer exist. Nothing is
  recompiled when an apply changes nothing.
- **Re-exporting no longer refuses over how you typed the path.** The console
  accepts a questline as `/Game/Path/Asset` or `/Game/Path/Asset.Asset`, but an
  export recorded whichever form it was given and compared the next one
  literally. Using the other spelling read as a *different questline* and the
  export refused, advising you to change the questline's ID - which would have
  been the wrong fix for a difference that was never real. Both sides are
  normalized now, and markers already written keep working.
- **`OnObjectiveDeactivated` now reports why it fired.** The hook has always run
  on both the completion path and the interruption paths, but couldn't tell them
  apart - an Objective wanting to release a reservation on abandon but not on
  success had to track that itself. `GetDeactivationReason()` now answers it
  during the call: `Completed` when the Objective reported an outcome,
  `Interrupted` when it was torn down without one. Non-breaking - the event
  signature is unchanged, so existing overrides keep working untouched.

## [0.6.1] — 2026-07-21 — Embedded Questline Rewards Fix

A fix release for questline-level rewards. In 0.6.0, a questline's own
completion rewards fired correctly when the questline ran on its own, but
were silently skipped when that questline was embedded inside another as a
linked node — the exact "fires on every use, standalone or embedded" case
the rewards release promised. Embedded questlines now deliver their own
completion rewards, so a reusable questline dropped into several parent
questlines pays out its authored rewards in every one.

### Fixes

- **A linked questline now grants its own completion rewards.** When a
  questline is embedded inside another and completes, the rewards authored on
  *that* questline (its whole-questline reward sets, keyed by outcome) now
  fire, crediting the completing player — matching how they already fired for
  a standalone questline. Rewards authored under a specific outcome and under
  Any Outcome both deliver.
- **Live reward queries reach embedded questlines.** Asking what a questline
  pays now returns results for a questline embedded inside another, not only
  for one running standalone.

### API

- **`Get Advertised Rewards` is renamed to `Get Advertised Rewards For Any
  Outcome`**, so it reads as the clear counterpart to `Get Advertised Rewards
  For Outcome`. The old name is redirected, so existing Blueprints retarget
  automatically with no action needed.

## [0.6.0] — 2026-07-19 — Rewards

The rewards release: granting rewards is now a first-class part of the graph,
on equal footing with objectives. Drop a reward node onto any completion path,
configure what it grants inline, and it fires when the flow reaches it. Rewards
broadcast to whoever's listening rather than being pushed at a fixed target, so
any actor can react to the grants it cares about. And you can ask a questline
what it pays *before* the player commits — the data a "do this task, get this
reward" screen needs — for a specific outcome, a whole node, or an entire
questline, live or straight off the asset.

### Reward nodes & adapters

- **Rewards are graph nodes now.** A *Grant Rewards* node wires onto any
  completion path and fires when activation reaches it. Its output continues
  the flow, so rewards drop inline anywhere — after a step, on a specific
  outcome, or on Any Outcome — with no special lifecycle to manage.
- **Rewards are self-configuring adapters.** Each reward on a node is an
  instanced object you configure in place. The framework doesn't dictate what
  a reward *is* — it's the adapter between "the flow reached here" and "apply
  this effect." Author one in C++ or Blueprint to compute loot, scale a value
  by player level, roll a table, or hand off to another system, then hand the
  result out. Reference rewards ship for the common cases (experience,
  currency, a loot table, a value scaled by the recipient, and a no-subclass
  generic reward you configure entirely in the details panel).
- **Rewards compute; they don't just hand out constants.** Because a reward is
  an adapter, it can read the completion context and look up whatever it needs
  from your game before granting — the recipient's level, difficulty, a
  data-driven table — so the granted value reflects live state, not a number
  frozen at author time.
- **Grants broadcast to recipients, not a fixed target.** When a reward fires,
  it publishes on its reward-type channel. Any actor with a *Reward Recipient*
  component that watches that type receives it and reacts — hierarchically, so
  a component watching a currency category catches every currency under it. The
  granting node doesn't need to know who's listening, and a recipient reacts
  only to the reward types it cares about.

### Advertising rewards ("do this, get this")

- **Ask what a completion pays, before it's earned.** A preview query returns
  what any content node advertises on a given outcome — the data a quest-giver
  hub, journal, or bounty board needs to show rewards up front. Ask for one
  outcome, or get the whole picture as a map of every outcome to its rewards.
- **Previews are computed live for the viewer.** A reward's advertised value is
  produced the same way it would be granted, without granting it — so a
  level-scaled reward previews the amount *this* player would actually receive,
  and re-querying tracks changes. Querying never grants.
- **Inspect an unstarted questline cold.** The same reward data is readable
  straight off a questline asset with no running game, so a catalog can show
  what a quest pays before the player has taken it.

### Questline-level rewards

- **A questline can pay out on its own completion.** Beyond rewards wired into
  the graph, a questline carries its own reward map — keyed by its final
  outcome — for "the whole questline grants this." These fire on every use of
  the questline, whether it runs on its own or embedded inside another, with no
  wrapper required. The completing player is credited automatically.
- **Author them where they belong, safely.** Questline-level rewards live on
  the questline in a dedicated Details-panel editor: pick an outcome from the
  ones the questline actually produces (or Any Outcome), and fill in the
  rewards. Change an outcome's key at any time and the rewards move with it —
  no re-authoring. If an outcome referenced by a reward ever goes away, the
  panel flags it and the compiler refuses until it's re-pointed, so a reward
  can't silently point at nothing.
- **See a linked questline's payout on the node.** When you place a questline
  inside another, its own completion rewards show on the node as a *Grants*
  summary — so a reward that fires on every use isn't hidden away on the other
  asset.

---

## [0.5.0] — 2026-07-06 — Persistence & Reusable Questlines

The persistence release: your quests now survive save/load in full. Every
running, completed, blocked, and prerequisite-waiting state restores exactly
where the player left off. And reusable questlines now run as independent
instances per placement, so the same authored questline embedded in several
contexts progresses on its own in each.

### Save / Load

Full quest progression saves and restores with one call each way, dropped
into whatever save game your project already uses. The plugin ships no
`USaveGame` of its own to adopt. SimpleQuest packs the complete state of
your quests — everything running, completed, blocked, and waiting on a
prerequisite, plus each objective's in-progress detail — into a single
serializable snapshot you embed in your own save, and reconstitutes it on
load exactly where the player left off.

The integration is struct-only. Capture the snapshot, drop it into your
monolithic save alongside the rest of your game's data, and write it
however you like. The snapshot is a plain value copy with no live object
references, so it hands cleanly to a background (async) save with no
game-thread hitch.

- **One call to save, one to load.** *Capture Quest State* returns the
  snapshot to embed in your save object. On load, a single *Restore Quest
  State* takes it back and reconstitutes everything: running quests,
  completed ones, in-flight objectives — and you never enumerate which
  questlines were active, because the save records that itself. The apply and
  graph-rebuild steps are also exposed separately (*Apply Quest Snapshot* /
  *Restore Quest Graphs*) for when you want to split them across a level
  transition — see the load flow below.
- **State resumes, not just "which quests are open."** A quest caught
  mid-objective returns mid-objective. A completed quest stays completed
  and its fact-driven consequences (opened doors, unlocks, journal
  entries) re-derive on load. A quest still waiting on a prerequisite
  keeps waiting and fires when the prerequisite is finally met. A
  counting objective comes back at its exact count. 
- **Resolution history persists, not just current state.** The full
  record of how every quest and step resolved — each outcome and authored 
  path, and each time it was entered — is captured and restored, so history 
  and outcome queries return the complete pre-save story on load, and 
  prerequisite gates that read that history stay satisfied exactly as 
  they were.
- **Objectives persist their own progress.** A custom objective type
  opts in by overriding a capture / restore pair, and the framework keys each
  objective's saved state to its stable identity and re-applies
  it after the objective rebuilds on load. The built-in counting
  objective already does this, and your own objectives carry whatever
  state they define.
- **Replayed events are marked as such.** The events that reconstruct
  quest state on load arrive flagged as catch-up rather than live, so an
  actor or UI that would normally play a transition — a patrol, an
  animation, a sound — can recognize the replay and jump straight to the
  settled state instead of acting out history.
- **Reconstructed events carry the full payload.** Before, a save/load
  restore — or any observer that binds after a quest is already running —
  delivered its catch-up events with only the quest tag filled in. Now the
  rich context rides along: the display name, the instigating actor, your
  `CustomData`, and the origin lineage, all rehydrated from the persisted
  registries. An actor or UI that reads those fields on live events sees
  the same data on the first post-load event volley, not a stub.
- **The load flow is level-transition-shaped.** The recommended sequence
  — load the save, apply the snapshot, then open your gameplay level —
  restores the data before the level's actors register, so givers,
  triggers, and HUD catch up to the restored state as they spawn, with no
  per-level wiring. Pass *Restore On Next Level Load* to *Apply Quest
  Snapshot* and the questline graphs rebuild themselves the moment your
  gameplay level opens. The whole load becomes apply-then-open with no
  second call in the destination level.
- **Starting a questline is idempotent.** Calling *Start Questline* on a
  questline that's already running — or one just restored from a save — does
  nothing, so you can fire it unconditionally from a level, GameMode, or
  PlayerController `BeginPlay` without a fresh start racing or overwriting a
  loaded game. A new game starts it once; a loaded game lets the restore
  reconstruct it.

### Reusable questlines run as independent instances

A questline embedded in another graph (a LinkedQuestline node) now runs as
its own independent progression *per placement*, instead of every embedding
of the same sub-questline collapsing into one shared run. Reuse a generic
"escort" or "delivery" questline in three places and you get three
independent runs, each with its own state.

- **Two addresses per instance.** Every instance publishes on its specific
  contextual tag (*this* placement) and on the sub-questline's class tag
  (*any* instance of the template). An observer binds "this escort" or "every
  escort" by choosing which tag it watches; activation always targets a
  specific instance.
- **Behavioral change.** Multi-embedding previously shared a single runtime
  progression. If you were relying on that convergence, make it explicit —
  funnel the placements together with an Activation Group (the signal portal)
  rather than depending on an implicit merge.

### Quest display data available from the first frame

A quest's authored display data — `DisplayName`, `Description`, and its
`DisplayData` asset — is now queryable by tag from game startup, without the
questline having to be active first. The compiler writes a compiled display
index alongside the tag data; the subsystem parses it at initialization and
eager-loads the referenced display assets, so `Get Display Name` /
`Get Display Description` / `Get Display Data` return authored content on
frame one.

- A nameplate, world-map marker, or chapter-select screen can show a quest's
  title before the player has reached it — no activation, no tick-delay
  workaround. The prior "query returns empty until the questline starts" race
  is gone.
- Generated per-project data (this index and the compiled tags) now lives in
  your project's `Config/`, not inside the plugin — so it survives PIE / Live
  Coding tag-tree rebuilds, and an engine-installed (read-only) plugin copy
  works.

### Blueprint log helper

- **`Log SimpleQuest Message`** — a BlueprintCallable on the SimpleQuest
  Blueprint library that writes to the `LogSimpleQuest` category at a chosen
  verbosity (`Error` / `Warning` / `Display` / `Verbose`). Blueprint-only
  projects can emit into the framework's log channel without a C++ shim.

### Breaking changes

- **`UQuestObjective::OnObjectiveActivated` is now a two-parameter event.**
  The single nested `FQuestObjectiveActivationContext` parameter is replaced
  by two: `const FQuestObjectiveAuthoredConfig& Authored` (the objective's
  authored configuration) and `const FQuestObjectiveRuntimeContext& Runtime`
  (the caller's runtime input — instigator, custom data, origin lineage). The
  0.4.1 deprecation notice telegraphed this; it has now landed.
  - **Adopter action:** any objective subclass overriding `OnObjectiveActivated`
    (a C++ `_Implementation` or a Blueprint override) must update its signature
    to the two parameters. Field semantics are unchanged — data that was on the
    nested context now reads from `Authored` (config) or `Runtime` (instigator /
    `CustomData` / origin); only the delivery shape changed. Signature changes
    can't be auto-redirected, so there's no CoreRedirect for this — update the
    override by hand.
  - The C++ dispatch entry point `DispatchOnObjectiveActivated` widened to match
    (`Authored`, `Runtime`, `FGameplayTag InOwningStepTag`).

### Fixed

- **Placed quest givers gate deterministically at startup.** A giver-gated
  quest activated at game start could skip its gate and go straight to Live
  instead of waiting in the giver's offer state. The gate check reads the
  "this quest has a giver" set, but a placed giver only populated that set at
  its deferred (next-tick) registration — which raced the synchronous startup
  activation (a placed actor's `QuestTagsToGive` is per-instance level config,
  invisible to the asset-registry scan, so only runtime registration saw it).
  Givers now *declare* themselves synchronously at component initialization —
  before any `BeginPlay` starts a questline — while keeping their live-state
  catch-up on the deferred tick. Placed givers gate reliably with no manual
  ordering, per-instance authoring intact. (A runtime-spawned or late-streamed
  giver still needs its retroactive re-gate — tracked separately.)

### Upcoming

- **Quest rewards.** Runtime and editor framework for creating 
  and delivering rewards. A standalone questline graph node allows 
  rewards to be issued under any circumstance. By following the
  same adapater pattern as the `UQuestObjective`, they maintain
  maximum flexibility to serve any game.
    

---

## [0.4.1] — 2026-06-17 — Authoring Primitives + Subscriber Routing

Patch release adding new authoring primitives (the **Prereq Gate**
utility node, an **Add / Remove / Clear Facts** node trio for direct
WorldState participation from questline graphs, and a **Resettable
Replay** node setting that makes pin-wired prerequisites re-gate when
replayable content runs again), giving
subscribers a way to opt out of the bus's hierarchical-delivery
default, and closing several latent gaps in the quest-resolution
attribution chain that surfaced once the new primitives were
exercised against real authoring patterns. It also broadens the
observer surface — a catch-all `OnAnyQuestEvent` delegate and a new
run-phase `ProgressRefused` event that completes the refusal-event
family — and adds a typed `CustomTag` designer channel on the shared
context base. Quest components (observer / trigger / giver) also gain
runtime add and remove of their watched-tag sets, so a spawned or
reconfigured actor can join an in-progress quest and catch up on the
spot.

### Prereq Gate utility node

A new graph primitive that gates an activation cascade on a
prerequisite expression. Wire the **Enter** input from any upstream
cascade source, the **Prerequisites** input from a prereq expression
(leaves through AND / OR / NOT combinators), and the **Forward**
output to whatever should fire once the conditions hold.

The gate handles the "complete these conditions in any order, then
proceed" pattern as a graph-visible primitive — no more wiring
phantom downstream Quests just to leverage their built-in prereq
gating. Sibling to Set Blocked, Clear Blocked, and Start Questline
under the Flow Control context-menu category.

- **Per-leaf-kind semantics done right.** Fact-keyed prereqs (raw
  WorldState facts — mutable state) wake on both addition and
  removal, so `NOT(Fact)` reads naturally. Path-keyed prereqs
  (quest resolutions, entries, named outcomes — append-only
  historical record) inherit monotonic behavior automatically.
  No designer-side toggle — the right semantic drops out of the
  leaf kind the designer wired.
- **Deduplicate against duplicate cascade arrival.** When a Step's
  completion BOTH satisfies the gate's last prereq AND cascades
  directly into the gate's Enter pin, the gate fires once for that
  cascade event — not once per arrival path. Achieved by per-
  cascade-event identity check; ResetTransientState clears the
  deduplication state on PIE re-entry.
- **Per-pin labels + tooltips + node-level tooltip** so the gate's
  three-pin geometry reads cleanly in the graph.

### Resettable Replay — prerequisites that re-gate on replay

Pin-wired prerequisites read a quest's permanent resolution history,
so once one is satisfied it stays satisfied for the rest of the
session. That's right for one-way progression, but it makes
repeatable content hollow: replay a chapter and its gates are already
open, because the upstream steps still count as resolved from the
first run.

The new **Resettable Replay** setting fixes that without touching the
historical record. It's a tri-state — **Inherit / On / Off** — on
every content node and on the questline graph asset itself. The
default is **Off**, the permanent behavior above, unchanged.

- **Set it On where a gate should reset.** The setting goes on the
  node being gated *on* — the one whose outcome pin feeds a
  Prerequisites input — not the node that holds the prerequisite.
  With that node On, a prerequisite wired from it re-gates whenever
  the content replays: the moment the node re-activates after
  completing, its satisfaction resets and the gate must be opened again.
- **The resolution history is never altered.** On adds a clearable
  per-run view alongside the permanent record. Replay clears the
  view, but the record stays intact. "Has this quest ever resolved this
  way" queries are unaffected — only the gate's per-run state resets.
- **Inherits down the graph.** Set Resettable Replay = On for the
  questline asset (or a container node) and the content inside
  inherits it. Override any node back to Off or On individually. Turn
  a whole chapter replayable from one place, or scope it to a single
  branch.
- **Resets automatically, or on demand.** A completed node clears its
  gate when it re-activates for another run. `Activate Quest` with
  **Bypass Prerequisites** resets it explicitly. For a reset *without*
  reactivating, **`Reset Quest Run State`** (SimpleQuest Blueprint
  library) clears a quest's per-run gate state directly — every
  resettable path mirror the quest has resolved through is cleared,
  while the permanent resolution history and the Completed anchor are
  left intact. It no-ops on a currently-Live quest (an in-flight run's
  mirrors are load-bearing). Use it to re-arm a set of gates before a
  manual replay.

### Fact-manipulation utility nodes

Three new utility nodes for direct WorldState fact manipulation from
the questline graph: **Add Facts**, **Remove Facts**, and **Clear
Facts**. Sibling to the Prereq Gate, Set Blocked, Clear Blocked, and
Start Questline entries under the Flow Control context-menu category.

Each node carries a `Facts` tag container (designer authors any
number of fact tags per node) and forwards activation immediately
after processing them.

- **Add Facts.** Asserts each tag into the WorldState subsystem,
  incrementing its ref-count. A `BroadcastMode` property chooses
  how the per-fact `FWorldStateFactAddedEvent` fires: `BoundaryOnly`
  (default; fires on the 0→1 transition only), `Always` (fires
  every call), or `Suppress` (never fires).
- **Remove Facts.** Decrements the ref-count for each tag. Same
  `BroadcastMode` semantics for the corresponding
  `FWorldStateFactRemovedEvent` — `BoundaryOnly` fires on the 1→0
  transition.
- **Clear Facts.** Hard-removes each fact regardless of ref-count.
  A `bSuppressBroadcast` flag chooses whether to fire the removal
  event (defaults to firing).

Use Add / Remove for tag-counted states that multiple authored
sources contribute to. Use Clear when authoring a definitive reset
point. Together with the Prereq Gate, these nodes let questline
graphs participate fully in the quest-agnostic fact system —
adopters can publish facts that listeners outside the quest system
react to, and gate quest activations on those same facts via the
gate.

### Subscriber-side routing mode

`USignalSubsystem`'s Subscribe API gains a `Routing` parameter that
lets subscribers pick the directional scope of their subscription.
The parameter is a plain enum (dropdown in the Details panel and on
K2 node pins) with four modes: **Exact Match**, **Ancestors**,
**Descendants**, **Bidirectional**.

- **Exact Match** — receive only direct publishes on the exact
  subscribed channel.
- **Ancestors** — also receive publishes on ancestor channels
  (reserved for future; currently a no-op on the subscribe side until
  publish-side dispatch lands).
- **Descendants** (default) — also receive publishes on descendant
  channels via the bus's hierarchical walk. Preserves prior behavior;
  every existing call site compiles and behaves unchanged.
- **Bidirectional** — both Ancestors and Descendants walks active.

Per-subscription narrowing:

- `UQuestGiverComponent` subscribes Exact Match for its
  `QuestTagsToGive`. An Observer or Giver bound to "Quest X" no
  longer receives noise from Quest X's inner-Step lifecycle events
  — handler-side filtering for that case is no longer necessary.
- `UQuestObserverComponent` author-facing `ObservedTags` entries
  gain a `Routing` dropdown in the Details panel. Default Descendants;
  designers can opt individual entries to Exact Match.
- `Observe Quest Lifecycle` K2 node gains a `Routing` pin. Designer picks
  per-call scope; default Descendants preserves prior behavior.
- BP-callable `SubscribeMessage` / `SubscribeMessageOfType` on the
  SimpleCore Blueprint library gain the same parameter.

### Quest-resolution attribution fixes

Three related framework gaps that the Prereq Gate exercised and
that this release fixes. All of them previously latent because the
typical Step's pin name happens to match the downstream Exit's
`OutcomeTag`; gaps surface when the two intentionally differ.

- **Exit's authored OutcomeTag now drives the questline-level
  resolution.** When a cascade terminates at an Exit / Outcome
  terminal at an asset's root scope, the questline resolves with
  the Exit's `OutcomeTag` — not the upstream Step's pin-name
  outcome that happened to lead there. The Step's pin name remains
  the routing-internal path identity; the Exit's tag is the
  public-facing outcome.
- **Utility-node Forward outputs participate in questline
  resolution.** A Prereq Gate (or any future utility node) whose
  Forward output reaches an Exit / Outcome terminal at the asset
  root scope correctly resolves the enclosing questline. Previously
  the cascade dead-ended silently — the resolution attribution
  was only captured for content-node outcome pins.
- **Questline-level lifecycle event published on the questline's
  own tag.** `FQuestEndedEvent` now fires on the questline's tag
  channel when the questline resolves, in addition to the Step's
  tag channel. Subscribers bound at the questline tag — including
  Exact Match subscribers, who otherwise would receive nothing —
  now receive a direct questline-level lifecycle event.

### Prereq deferral correctness — subscription cleanup

Internal fix to `UQuestNodeBase::DeferActivation`: re-deferring a
node that's already waiting on prereqs now correctly unsubscribes
its existing leaf handles before re-subscribing. Previously the
re-subscribe would orphan the prior handles in the SignalSubsystem
(still firing, no longer tracked, can't be cleaned up via
`UnsubscribeAll`), producing spurious wake-up firings on future
fact events. Affects any node whose Activate is called multiple
times while still in the deferred state — most visibly the Prereq
Gate, but content-node prereq deferral inherits the fix too.

### Activate Quest — prerequisite bypass

`Activate Quest` gains an optional **Bypass Prerequisites** input. When
set, the quest activates immediately: its prerequisite expression is
skipped, and any prerequisite wait the quest was already holding is
cancelled. Default off leaves the normal prereq-gated behavior unchanged.

For flows that deliberately start a quest out of its gated order — a
chapter-select / unlock screen, a debug "jump to here" control, or
save-restore reconstituting a quest that was already past its gate. The
wait-cancellation is what makes the unlock case safe: a quest that was
armed and waiting on a prerequisite won't later re-activate on its own
once that prerequisite is belatedly satisfied, so jumping ahead and then
completing the content you skipped doesn't double-fire the quest you
jumped to.

### UI display data — Phase 1 (preview)

Per-node `DisplayName` and `Description` properties on quest content
nodes, plus a marker `UQuestDisplayData` base class for adopter-
authored richer UI metadata schemas. Queryable via
`UQuestStateSubsystem::GetDisplayName` / `GetDisplayDescription` /
`GetDisplayData` with derived-fallback defaults (e.g., a formatted
leaf name when `DisplayName` is unset). Phase 2 — UI display data
sourced through the adopter-pluggable resolver pattern — lands
in 0.5.0.

### Runtime watched-tag mutation on quest components

The watched-tag containers on the quest components — `ObservedTags`
(Observer), `StepTagsToTrigger` (Trigger), `QuestTagsToGive` (Giver) —
are edit-time configuration, read once when the component registers.
New BlueprintCallable APIs change what a component watches **at runtime**:

- **Observer** — `AddObservedTag` / `RemoveObservedTag`
- **Trigger** — `AddTagsToTrigger` / `RemoveTagsFromTrigger`
- **Giver** — `AddTagsToGive` / `RemoveTagsFromGive`

Add a tag whose quest is already in progress and the component catches
up on the spot — the observer's lifecycle events replay, a trigger
activates (and `SendTriggerEvent` begins participating), a giver's
availability set updates. Remove a tag and it unsubscribes cleanly; if
the component was mid-activation on that tag, the closing half of the
pair fires (`OnQuestTriggerDeactivated`, or a giver availability
change) so bound UI tears down instead of stranding "on".

Enables components whose watched set changes during play — an NPC giver
whose offered quests shift with world state, or a trigger volume
re-pointed at different steps without respawning the actor.

### Source query API

A new runtime channel exposing which Trigger / Giver / Observer
components in the world handle a given quest tag. Closes the
blocker-introspection loop — adopters with a quest tag in hand (from
an `FQuestActivationBlocker` payload, a UI list, or anywhere else)
can ask the framework "which actor offers this quest?" without
maintaining a parallel tag → actor registry on their side.

- **`Get Active Triggers For Tag`**, **`Get Active Givers For Tag`**,
  **`Get Active Observers For Tag`** — BP-callable functions on the
  SimpleQuest Blueprint library, returning an array of
  `FQuestRoleSourceInfo` entries. Each entry carries the live
  component reference, the live actor reference, and the tag the
  query resolved through. Designers drive nav hints, world-map
  markers, "head to X" arrows, and similar follow-ups directly from
  these references.
- **`Get Active Objective For Tag`** — returns the currently-live
  `UQuestObjective` instance for a given Step tag. Useful for UI that
  needs to bind directly to the Step's objective during its Live
  window (progress UI, hint panels, etc.).
- **Alias-aware queries.** A query against either the standalone
  form of a LinkedQuestline-inlined Step or the contextual form
  returns the same result. Designers don't need to know which
  compile context a Step is currently active under — the answer is
  consistent across every alias.
- **Self-registration.** Trigger / Giver / Observer components
  self-register at `BeginPlay` and unregister at `EndPlay` — no
  designer wiring required. Stale entries from destroyed actors
  filter out automatically.

### Objective self-introspection

`UQuestObjective` gains a small set of accessors letting an objective
discover its own position in the framework's tag address space and
find the actors targeting its Step — without manual outer-chain walks
or adopter-side side-registries.

- **`Get Owning Step Tag`** — the contextual tag of the Step that
  hosts this objective. Valid from `OnObjectiveActivated` onward.
- **`Get Owning Step Alias Tags`** — every additional perspective
  tag the framework has registered for the Step (typically empty
  outside the LinkedQuestline-inlined case).
- **`Get Triggers Targeting This Step`** / **`Get Givers Targeting
  This Step`** — convenience accessors chaining the owning-step tag
  into the source query API above. Lets an objective enumerate the
  actors authored to target it, e.g. to cache a trigger set at
  activation and present "X of M complete" UI per-event.

### Multi-target Objective surface

New framework primitive for per-target satisfaction signalling plus a
turnkey example Objective exercising the surface end-to-end. Closes the
"interact with all N target actors, disable each as they tick off"
authoring pattern without requiring adopters to maintain a parallel
tag → actor registry on their side.

- **`Publish Trigger Satisfied`** — new BP-callable on
  `UQuestObjective`. Pass an `FQuestObjectiveTriggerContext` whose
  `TriggeredActor` names the specific actor whose contribution was
  consumed. The framework publishes `FQuestTriggerSatisfiedEvent` on
  the step's tag channel (with multi-channel alias fan-out); Trigger
  Components on the satisfied actor filter by own-actor and react
  via their `OnQuestTriggerSatisfied` delegate.
- **`On Quest Trigger Satisfied`** — new multicast delegate on
  `UQuestTriggerComponent`. Carries `(QuestTag, MatchedChannel,
  FQuestTriggerSatisfiedEvent)`. Adopters bind to disable trigger
  visuals / collision / interaction prompts per-target while the
  step continues for the remaining targets. Own-fire filter
  (`SatisfiedActor == GetOwner()`) applied internally before broadcast.
- **`UInteractAllTargetsObjective`** — new example Objective subclass
  under `Objectives/Examples/`. Discovers its target set at activation
  via `Get Triggers Targeting This Step` (no authoring on the Step
  beyond assigning the objective class). Tracks per-actor satisfaction;
  publishes the new event per-tick; completes with the new outcome
  `SimpleQuest.Outcome.AllTargetsInteracted` when every target has
  fired. Designed as a reference shape for adopter multi-target
  objectives.

Adopter wiring on each target actor:
1. Add a `UQuestTriggerComponent` with `Step Tags To Trigger`
   including the Step's tag.
2. Call `SendTriggerEvent` from interaction code (overlap, interact
   key, etc.).
3. Optionally bind `OnQuestTriggerSatisfied` to drive per-target
   visual disable.

### Lifecycle event coverage — Activated event broadening

`FQuestActivatedEvent` now fires from every content node activation
path, not just giver-gated quests. Adopters building lifecycle-aware
UI no longer have to mix-and-match Activated and Started bindings
to cover both giver and non-giver authoring patterns.

- **Every content node fires Activated when execution reaches it.**
  Giver-gated, non-giver-gated, and asset-level scope entry all
  emit `FQuestActivatedEvent` on the node's tag channel.
- **Asset-level publish.** Starting a questline now publishes
  `FQuestActivatedEvent` and `FQuestStartedEvent` on the questline's
  own tag at scope entry, plus writes the asset-level **Live** state
  fact. Adopters binding `Observe Quest Lifecycle` to the questline tag
  receive the asset-level activation alongside per-content-node
  events. The questline's `DisplayName` / `Description` /
  `DisplayData` are also registered against the questline tag at
  graph-registration time, so the same subscriber can query authored
  display content for the asset-level event.
- **Activated and Started carry distinct semantics now.** Activated
  fires when execution reaches a node ("show the player what's
  starting"); Started fires when the node is Live with objectives
  bound and progress tickable. Both fire for every node; UI elements
  generally want Activated, gameplay reactors (triggers, completion
  watchers) generally want Started.
- **Catch-up reconstruction extended.** Late subscribers binding mid-
  session via `Observe Quest Lifecycle` now reconstruct `Activated` from
  either the **Live** or **PendingGiver** state facts. Reconstruction
  is routing-aware (Exact Match returns only the subscribed tag;
  Descendants fans out across every known descendant) and parent-
  first ordered so a subscriber bound on a questline tag receives
  the asset-level events before per-content-node events — same
  ordering the live cascade naturally produces.
- **Symmetric with §4.36 close-out.** The asset-level Live fact +
  questline-tag publish at activation mirrors the Completed fact +
  questline-tag publish at resolution that landed in §4.36. Adopters
  see consistent asset-level lifecycle signal at both ends.

### Lifecycle display data sample — `UQuestLifecycleDisplayData`

A new `UDataAsset` subclass shipping under `Display/Samples/` that
gives adopters a turnkey shape for per-lifecycle-event narrative
text. Designers populate beat arrays once on the data asset;
lifecycle subscribers consume them per event type.

- **Per-event narrative beats.** `Activated Beats`, `Enabled Beats`,
  `Started Beats`, `Disabled Beats`, `Deactivated Beats`, `Blocked
  Beats`, `Unblocked Beats`, `Activation Failed Beats`, and `Progress
  Refused Beats` are each an `FQuestNarrativeBeats` wrapper carrying a
  `TArray<FText>`. Designer authors any number of beat strings per
  event; UI iterates them at delivery time. The set now covers every
  observable lifecycle event, including the offer-phase and run-phase
  refusals.
- **Outcome-keyed completion beats.** `Completed Beats By Outcome` is
  a `TMap<FGameplayTag, FQuestNarrativeBeats>` keyed by outcome tag.
  Different outcomes can carry different completion text — `Victory`
  beats vs. `Defeat` beats, etc.
- **`Get Completed Beats` accessor with fallback chain.** Blueprints
  access completion beats through `GetCompletedBeats(OutcomeTag)`
  which returns the exact-outcome entry if present, falls back to a
  shared all-outcomes entry if authored, returns empty otherwise.
  The raw map is protected — adopters can't accidentally bypass the
  fallback by binding the map directly.
- **Extends `UQuestDisplayData`** — the marker base class introduced
  in §4.34 Phase 1. Adopter subclasses with different schema shapes
  (richer text, audio refs, etc.) compose alongside this sample
  via the same base.
- **Assignable on every content node.** Pick the data asset in the
  node's `Display Data` UPROPERTY; queryable at runtime via `Get
  Display Data` and cast to `UQuestLifecycleDisplayData`.

### SimpleUI — Typewriter Text Block FText migration

The Typewriter Text widget's queue API migrates from `FString` to
`FText` throughout, removing the `.ToString()` losses adopters were
hitting when piping localized strings into the widget.

- **All queue API methods take `FText`.** `Queue Text`, `Queue
  Texts`, `Insert Text At`, `Replace Text At`, `Get Queued Texts`
  (renamed from `Get Queued Strings`) — every input and the
  collection getter operate on `FText` directly.
- **Localization-respecting.** `FText` carries its namespace +
  source-string-key context through every queue operation;
  per-language displays update automatically when the project's
  active culture changes.
- **Empty-`FText` no-op semantic.** An empty `FText` queued via any
  entry path silently no-ops — the widget's internal guards check
  `IsEmpty` (not `IsEmptyOrWhitespace`), so whitespace-only entries
  are honored as legitimate designer-authored padding beats ("wait
  two seconds, show nothing, advance").
- **Per-character internals unchanged.** The internal display state
  is still `FString` (per-character revealing happens in string
  space); the `OnCharAdded` delegate still receives `FString`
  chunks. The migration is at the queue input/output boundary —
  exactly where adopters interact with the widget.

### Picker categories extensibility

K2 node Outcome and Questline pickers gain a settings-driven
extensibility point. Projects bridging quest outcomes / identities
with their own tag trees can now extend the picker filters without
forking source.

- **`Project Settings → Plugins → Simple Quest → Authoring`** —
  two new arrays: `Additional Outcome Picker Categories` and
  `Additional Questline Picker Categories`. Each entry is a tag
  prefix (e.g., `Game.Outcome`, `MyStudio.Quest`) whose descendants
  will appear in the picker alongside the framework default.
- **Affects the K2 node pickers** for the Complete Objective
  (Outcome) and Observe Quest Lifecycle (Questline) nodes. Designers
  see their own tag tree alongside `SimpleQuest.Outcome` /
  `SimpleQuest.Questline` without scrolling through unrelated
  project tags.
- **Live refresh.** Settings change refreshes open Blueprints
  automatically — no close-and-reopen needed to see the new
  categories in pickers.
- **UPROPERTY-bound pickers** (Observer's `ObservedTags`, Giver's
  `QuestTagsToGive`, etc.) still show only the SimpleQuest namespace
  in their pickers; UPROPERTY meta is compile-time baked. Settings-
  driven extension of those surfaces is planned for a future
  release if adopter demand surfaces.
- **Two compose-time rules enforced** (violations dropped with a
  warning log):
  - Entries under the framework-owned SimpleQuest namespace are
    rejected — extend with your own namespace.
  - Entries that overlap each other (duplicates, parent/child
    pairs) are pruned to one — the underlying gameplay-tag picker
    can't render overlapping namespace roots without crashing.

### Tag picker — click the label to open

The prefix-stripped tag pickers on quest graph nodes (Exit outcome chips,
Activation Group and Prerequisite Rule tag chips) now open the tag menu
when you click the tag label itself, not only the small dropdown arrow
beside it — matching the click behavior of the standard engine tag picker.

### Activation context restructure — deprecation notice (0.5.0)

`UQuestObjective::OnObjectiveActivated`'s single-parameter signature
is scheduled for restructure in 0.5.0 alongside save/load. The new
shape splits Authored/Runtime context onto the function signature
itself (two parameters — `FQuestObjectiveAuthoredConfig& Authored`,
`FQuestObjectiveRuntimeContext& Runtime`) instead of the current
nested struct. Adopter override sites will need to update their
signature when 0.5.0 ships (FunctionRedirects can't auto-fix
signature changes). Payload data and field semantics remain intact;
only the delivery container changes.

Doc-comment `UPCOMING CHANGE` blocks have been added to
`UQuestObjective::OnObjectiveActivated`,
`FQuestObjectiveActivationContext`, and its `Authored` / `Dynamic`
sub-struct fields telegraphing the change for adopters reading the
headers (IDE quick-docs or auto-generated API docs).

### Catch-all lifecycle delegate — `OnAnyQuestEvent`

`UQuestObserverComponent` gains a single catch-all delegate that fires
for every lifecycle event the observer receives, packaged into one
`FQuestLifecycleEventReport`. Broad-audience consumers — quest-log
HUDs, audio routers, telemetry — bind once and branch on event type,
instead of binding all ten per-type delegates and fanning them into
the same handler.

- **`FQuestLifecycleEventReport`** carries `QuestTag`, `MatchedChannel`,
  `EventType`, `Payload`, `OutcomeTag` (populated on Completed), and
  `GiverActor` (populated on Started, Give Blocked, and Progress
  Refused). The common fields a broad consumer needs; consumers wanting
  richer event-specific data (progress counts, blocker arrays) still
  bind the corresponding narrow delegate.
- **`EQuestLifecycleEventType`** — a `uint8` `BlueprintType` enum
  identifying which event arrived (the single-value companion to the
  multi-select `EQuestEventTypes` exposure bitmask), usable as a
  Blueprint `Switch` operand in the catch-all handler. Includes a
  `None` value for configuration use ("no event selected"); runtime
  dispatch never emits `None`.
- **Gated by the same per-tag opt-in flags** as the narrow delegates
  (`FObservedQuestEventSettings`) — events whose per-tag flag is off
  don't fire the catch-all. Bind `OnAnyQuestEvent` *or* the narrow
  delegates, not both, unless you want the same event delivered twice
  (there's no framework-side cross-subscription dedup).
- **Stays a thin fan-out, not a discriminating firehose** because the
  bus's subscribe-time filtering (per-tag flags, outcome filter,
  routing mode) has already narrowed delivery by the time it fires.

### Run-phase refusal event — `FQuestProgressRefusedEvent`

The refusal-event family now spans all three lifecycle phases: offer
(`FQuestActivationFailedEvent`), give (`FQuestGiveBlockedEvent`), and —
new — run (`FQuestProgressRefusedEvent`). It fires when an interaction
(typically a trigger) tries to progress a step that's structurally
reachable but can't advance: a prerequisite isn't met, or the step is
Blocked.

- **Observable through the standard surfaces.** New
  `UQuestObserverComponent::OnQuestProgressRefused` delegate plus a
  `bObserveProgressRefused` per-tag opt-in flag, and it flows through
  `OnAnyQuestEvent` automatically. Carries the blocker array and the
  originating trigger context, so adopter UI can surface contextual
  "can't do that yet, because X" feedback.
- **`ProgressRefused`** added to both `EQuestEventTypes` (exposure
  bitmask) and `EQuestLifecycleEventType` (arrival identifier).
- The struct is the former `FQuestTriggerBlockedEvent`, renamed and
  broadened — see Breaking changes for the migration.

### Per-context `CustomTag` — typed single-tag designer channel

`FQuestContextBase` (the shared base for trigger contexts, activation
contexts, and event payloads) gains a `CustomTag` `FGameplayTag` field
— a lightweight typed complement to the existing `CustomData`
(`FInstancedStruct`) for the common case where the game-specific data a
source carries is just a single tag (outcome routing, category, variant
selector).

- **No category filter.** Adopter-defined and framework-agnostic,
  symmetric with `CustomData`'s zero type restriction. The framework
  never interprets it; consumers read and branch on it.
- **Flows through the full pipeline.** A trigger's `CustomTag` rides
  through the trigger → objective boundary (readable in
  `TryCompleteObjective`) and back out onto completion / progress
  event payloads, the same as `CustomData`. Lets one trigger among
  several tell a shared objective which named outcome to resolve,
  without packing a one-field struct into `CustomData`.

### `Get Direct Parent Tag` — SimpleCore tag helper

A small `BlueprintPure` helper on the SimpleCore Blueprint library
returning a gameplay tag's direct parent (`X.Y.Z` → `X.Y`; an invalid
tag when the input is root-level or invalid). Exposes
`FGameplayTag::RequestDirectParent` to Blueprint graphs that walk tag
hierarchies — e.g., resolving a parent entry from a child's tag.

### Block now gates trigger progress

A Blocked step now refuses trigger-driven progress, not just gives and
(re)activation. Previously a manually Blocked step (the **Set Blocked**
node or `Set Quest Blocked`) would still complete when its trigger fired —
Block was enforced at the giver and at activation, but the trigger →
objective path checked only prerequisites, never the Blocked state. Firing
a trigger against a Blocked step now publishes a progress-refused event
(with the blocker reason set to **Blocked**, distinct from a prerequisite
refusal) and the step holds until it's cleared. Block still leaves the
trigger active and interactable — it refuses progress without disabling the
target, the same way it leaves a giver visible.

### `Is Quest Blocked` — lifecycle-state query

A `BlueprintPure` **Is Quest Blocked** on the SimpleQuest Blueprint library,
completing the lifecycle-state set alongside `Is Quest Live`, `Is Quest
Completed`, and `Is Quest Pending Giver`. Returns whether a quest or step
currently holds the Blocked state — for driving UI enablement, interactable
affordances, or any logic that needs to branch on whether a target is
blocked.

### Components join an in-progress quest cleanly

Quest components (observers, triggers, givers) now finish their registration
and catch-up one tick after `BeginPlay` instead of during it. A component's
`BeginPlay` runs before its owning actor's, so a component coming online into
an already-running quest could previously fire its catch-up — a Started cue,
an availability change, a trigger's activation — before the actor had finished
its own setup (built its materials, bound its delegates). Deferring a single
frame guarantees the actor is fully initialized first: spawn a trigger or
giver at runtime into a quest that's already live and it now syncs to the
current state with no setup-order workarounds. A trigger spawned onto an
already-live step also receives its activation event, which it previously
missed.

### Observer components replay *Activated* when joining a running quest

An observer component bound to a quest's `Activated` event now receives it
when the component joins a quest that's already live — including a quest that
started at game launch. Previously the component's catch-up reconstructed only
`Started` for a running non-giver quest, so a binding on `Activated` saw
nothing until the next live event. The `Observe Quest Lifecycle` Blueprint node
already reconstructed `Activated` from live state (see *Activated event
broadening* above); the component now matches it, so both observer surfaces
replay identically on join.

### Deactivation cascades pass through inactive nodes

A node's **Deactivated → Deactivate** wiring now relays the teardown to its
downstream nodes even when the node the cascade reaches has nothing of its own to
deactivate — one that's already resolved, or was never activated. Previously the
cascade halted at the first such node, so a teardown chain routed through a
completed node never reached anything past it.

An authored deactivation chain now tears down everything downstream regardless of
which nodes along the way have already finished — useful when the chain runs
through steps the player may have completed in any order. A node still emits its
own `Deactivated` event (to the components and observers bound to it) only when it
genuinely transitioned from active to deactivated, so passing the cascade through
an already-inactive node never fires a spurious deactivation. Cyclic and fan-in
teardown wiring is guarded against re-entry.

### Breaking changes (compiled-data + signatures)

- **`FQuestPathNodeList::ExitedGraphTags`** (and
  `UQuestNodeBase::ExitedGraphTagsOnAnyOutcome`) replaced by
  `ResolvedGraphs` / `ResolvedGraphsOnAnyOutcome` carrying the new
  `FQuestGraphResolution { GraphTag, OutcomeTag }` struct. **Recompile
  every questline asset after upgrade** — older compiled data drops
  the asset-resolution attribution silently (questline-level
  resolutions stop firing).
- **`UQuestObserverComponent::GetImplicitlyObservedTags`** return
  type changed from `FGameplayTagContainer` to
  `TArray<FQuestObservedTagSpec>`. Adopters who subclassed Observer
  with their own bridge override need to update the return type
  and wrap each tag in `FQuestObservedTagSpec { Tag, Routing }`.
  Default routing preserves prior hierarchical behavior.
- **`FQuestResolutionRecordedEvent` and `FQuestEntryRecordedEvent`**
  gain an `OriginatingEventID` field. New constructor overloads
  added; existing constructors preserved. Subscribers reading the
  events are unaffected (the field's just there to read).
- **`UQuestManagerSubsystem::SetQuestResolved`** /
  `UQuestStateSubsystem::RecordResolution` / `RecordEntry` gain a
  trailing optional `FOriginatingEventID` parameter. Existing call
  sites compile unchanged via the default argument; cascade-driven
  callers should pass the cascade's `OriginatingEventID` to enable
  per-event dedup downstream.
- **`UQuestObjective::DispatchOnObjectiveActivated`** signature
  widened to take a trailing `FGameplayTag InOwningStepTag`
  parameter. Only direct C++ caller is `UQuestStep::ActivateInternal`
  internally — adopter Blueprint objective subclasses and standard
  C++ overrides of `OnObjectiveActivated_Implementation` are
  unaffected.
- **SimpleCore subsystem header paths.** `USignalSubsystem` and
  `UWorldStateSubsystem` headers moved from `Signals/` and
  `WorldState/` into a flat `Subsystems/` directory, matching the
  convention SimpleQuest already uses. Adopter C++ code that
  `#include`s these directly needs to update the path:
  - `#include "Signals/SignalSubsystem.h"` → `#include "Subsystems/SignalSubsystem.h"`
  - `#include "WorldState/WorldStateSubsystem.h"` → `#include "Subsystems/WorldStateSubsystem.h"`
  No source-level API change; just file location. BP-level usage
  (Observe Quest Lifecycle, Add/Remove/Clear Fact utility nodes, the
  SimpleQuest BP library queries) is unaffected.
- **`UQuestTriggerComponent::SetActivated` and `SetTriggerSatisfied`
  removed.** Both were `BlueprintNativeEvent`s with no-op default
  impls. The framework's per-step lifecycle signals are now exclusively
  the rich delegates `OnQuestTriggerActivated`, `OnQuestTriggerDeactivated`,
  `OnQuestTriggerSatisfied`, `OnQuestTriggerResponded`, and
  `OnQuestTriggerBlocked`, each carrying the full event payload.
  Adopters previously overriding these BlueprintNativeEvents via
  component subclassing should bind the corresponding delegates
  instead — the rich delegates fire on the same lifecycle transitions
  with strictly more information.
- **`UQuestTriggerComponent::OnQuestTriggerActivated` delegate
  signature widened.** Previously `(bool bIsActivated)`; now
  `(FGameplayTag QuestTag, FGameplayTag MatchedChannel,
  FQuestStartedEvent Event)` matching the rich-payload pattern of
  the other trigger delegates. Adopter bindings need to update the
  handler signature; the payload carries the original `Event.QuestTag`
  identity plus the full started-event context.
- **`ESignalRoutingFlags` renamed and reshaped to `ESignalRoutingMode`.**
  The bitmask-style `UENUM(Flags)` is replaced by a plain
  `UENUM(BlueprintType)` with four discrete modes: `ExactMatch`,
  `Ancestors`, `Descendants`, `Bidirectional`. Routing pins / fields
  now render as a dropdown instead of a bitmask checkbox set. C++
  call sites pass the enum value directly (no `static_cast` from
  `int32`); UPROPERTY meta `Bitmask` + `BitmaskEnum` annotations
  removed at every site. A CoreRedirect entry handles the type +
  value renames for enum-typed properties; Blueprint K2 nodes that
  manually overrode the previous bitmask `int32` `Routing` pin may
  reset to the default `Descendants` on first load (re-pick the
  intended mode if needed). Helpers `FSignalRoutingDefaults::
  IncludesDescendants` and `IncludesAncestors` replace the prior
  `EnumHasAnyFlags(...)` checks at dispatch sites.
- **SimpleUI Typewriter Text Block queue API migrated `FString` →
  `FText`.** `Queue Text`, `Queue Texts`, `Insert Text At`, `Replace
  Text At`, and `Get Queued Texts` (renamed from `Get Queued
  Strings`) now take/return `FText`. Adopters with C++ or BP call
  sites passing `FString` need to wrap with `FText::FromString(...)`
  at the call boundary (or migrate the upstream value to `FText`
  directly to preserve localization context). The per-character
  internals and `OnCharAdded` delegate still operate in `FString`.
- **Compiler no longer substitutes `NodeLabel` for empty
  `DisplayName`.** Content nodes with an empty authored `DisplayName`
  now produce an empty runtime `DisplayName` (was: silent fallback
  to the editor-visible `NodeLabel`). Adopters who were relying on
  the implicit fallback for any content node should either author
  the desired `DisplayName` explicitly or pipe `NodeLabel` through
  themselves at the consumer.
- **`Bind To Quest Event` renamed to `Observe Quest Lifecycle`.** The
  K2 async-action node, its underlying class, and the BP library
  factory function all rename for naming honesty — the node is a
  latent observer of lifecycle state, not an explicit
  delegate-binding operation, and the new name reflects the
  designer-facing role rather than the subscription mechanism
  underneath. CoreRedirects (`ClassRedirect` for the async-action
  class, `ClassRedirect` for the K2 node class, `FunctionRedirect`
  for the factory function) auto-migrate saved Blueprint graphs and
  any C++ code referencing the names by reflected path. Specifics
  for adopters touching these directly:
  - K2 node display name `Bind To Quest Event` → `Observe Quest
    Lifecycle`.
  - Async-action class `UQuestEventSubscription` →
    `UQuestLifecycleObserver`.
  - K2 node class `UK2Node_BindToQuestEvent` →
    `UK2Node_ObserveQuestLifecycle`.
  - BP library factory `USimpleQuestBlueprintLibrary::BindToQuestEvent`
    → `USimpleQuestBlueprintLibrary::ObserveQuestLifecycle`.
  - The `ExposedAsyncProxy` reference output on the K2 node renames
    from `Subscription` to `Observer`. Existing graphs auto-update
    via the class redirect; saved variable pin names in BP graphs
    that captured the old `Subscription` name will need a one-time
    re-wire (the var-pin's underlying type updates correctly, only
    its label is stale until re-touched).
  - C++ headers move alongside their classes:
    `BlueprintAsync/QuestEventSubscription.h` →
    `BlueprintAsync/QuestLifecycleObserver.h`, and
    `K2Nodes/K2Node_BindToQuestEvent.h` →
    `K2Nodes/K2Node_ObserveQuestLifecycle.h`. Adopter C++ code
    `#include`ing these directly updates the path. C++ adopter code
    referencing the class name itself auto-resolves via the
    reflection redirect; direct C++ symbol references update at
    next recompile.

- **`FQuestTriggerBlockedEvent` renamed to `FQuestProgressRefusedEvent`.**
  The struct was always semantically a "progress refused" signal; the
  rename aligns the name with the meaning and broadens it onto the
  lifecycle observation surface (the new `OnQuestProgressRefused`
  delegate, `bObserveProgressRefused` flag, and `OnAnyQuestEvent`
  coverage — see *Run-phase refusal event* above). `UQuestTrigger-
  Component`'s own `OnQuestTriggerBlocked` delegate keeps its name for
  now and references the renamed struct. A `CoreRedirect` (`Struct`
  rename) auto-migrates saved Blueprint data and reflected C++
  references; direct C++ `#include` / symbol references update at next
  recompile.

### Known limitations

- The Prereq Gate's per-cascade dedup covers Path-keyed prereqs
  (Quest Resolution, Entry, Path, Outcome leaves) but not raw Fact-
  keyed prereqs — `FWorldStateFactAddedEvent` /
  `FactRemovedEvent` are SimpleCore primitives and don't carry the
  SimpleQuest-specific `OriginatingEventID`. A gate whose prereqs
  include raw Fact leaves can double-fire under the same authoring
  pattern. Rare in practice; flag if it surfaces.

### Fixed

- **Tag rename propagation no longer suppressed by unrelated compile
  errors.** Renaming a node while another node in the same compile
  has an unrelated error (e.g., an unset Objective on a different
  Step) used to silently drop the rename — the picker would update
  but the `OldName → NewName` redirect never landed, leaving loaded
  actor instances stuck on the old tag with nothing in the redirect
  map to heal them. Both compile entry points (per-graph editor
  button + Compile All toolbar command) now capture rename intent
  regardless of compile success; the rename gets propagated even
  when other errors fire elsewhere in the graph.
- **Reused-tag rebinding prevention.** Renaming a content node to
  a label that was previously renamed away from another node is
  now refused at the rename gate with a helpful error. Previously,
  the cross-chain redirect surgery during compile would silently
  free the old label as a fresh target, and unloaded assets
  (sublevels, data tables, BP CDOs) still referencing the old
  label would silently re-bind to the new owner on next load.
  The new check consults the GameplayTag redirect map at rename
  time and blocks reuse with a message pointing at
  `Project Settings → GameplayTags → Gameplay Tag Redirects` for
  the cleanup affordance when the reuse is intentional.
- **Display data queries now return authored content.** The compiler
  previously wasn't copying authored `DisplayName` / `Description` /
  `DisplayData` UPROPERTYs from content nodes onto their runtime
  instances, so `Get Display Name` / `Get Display Description` /
  `Get Display Data` on `UQuestStateSubsystem` always saw empty
  registry records. `Get Display Name` additionally hid the bug by
  silently falling back to a derived leaf-name reformat of the tag
  (e.g., `"Mayor.Tea.Time"` → `"Mayor Tea Time"`), making it look
  like authored content was working. Three-part fix:
  - **Compiler now copies the UPROPERTYs at compile time** so the
    runtime registry records carry the authored values.
  - **`Get Display Name` / `Get Display Description` / `Get Display
    Data` now return empty / null on missing records and log a
    `Warning` on `LogSimpleQuestState`.** The previous derived-leaf-
    name fallback in `Get Display Name` is removed. Loud failure
    surfaces missing-data bugs (registration gaps, compile drift)
    where the silent fallback masked them. Adopters who want auto-
    derived names can call `FQuestTagComposer::FormatTagForDisplay`
    explicitly; they're not forced into it as the framework default.
  - **NodeLabel fallback for empty `DisplayName` is removed.** An
    empty authored `DisplayName` is now treated as the designer's
    explicit "don't pipeline anything to display" signal — the
    compiler no longer substitutes the editor-visible `NodeLabel`.
    Paired with the loud-failure mode above and the Typewriter
    widget's empty-`FText` no-op (this release), the signal is
    clean end-to-end: empty author → empty registry → empty query
    → silent widget. Adopters who want to pipe the node label
    explicitly can read it via `NodeLabel` and queue it themselves.
- **`OnQuestObjectiveProgress` no longer auto-fires from inside
  `CompleteObjectiveWithOutcome`.** Previously, completing an
  objective implicitly broadcast a final Progress event before the
  Completion event, regardless of whether the objective had called
  `ReportProgress` on the same trigger. This caused duplicate
  Progress events for objectives that called `ReportProgress`
  themselves before completing, and produced spurious Progress
  events for objectives that have no per-fire progress semantic
  at all (e.g., binary "interacted yes/no" objectives). Progress
  is now purely explicit: the framework never auto-fires Progress.
  Objectives that want a final X/X tick before completion call
  `ReportProgress` explicitly first, then `CompleteObjectiveWithOutcome`.
  `UCountingQuestObjective::AddProgress` was updated cooperatively
  to preserve its existing observable "final X/X tick before
  completion" behavior — Counting-objective adopters see no
  behavior change. Listeners subscribing to Progress no longer
  receive events from objectives that never call `ReportProgress`,
  removing the need for defensive event-shape filtering.
- **`UTypewriterTextBlock::IsIdle` now correctly reports idle from
  inside `OnFinalDisplayDelayEnd` handlers.** Previously the
  `NextTextDelay` timer handle was still considered active by UE's
  TimerManager during the broadcast, so listeners querying
  `IsIdle()` (e.g., to decide whether to advance a queued display
  pipeline from a HUD-level joint-idle gate) saw the widget as
  still-not-idle. Fixed by explicitly clearing `NextTextDelayHandle`
  before the broadcast. Adopters relying on `IsIdle()` from within
  `OnFinalDisplayDelayEnd` handlers will now see the expected
  post-natural-completion state.
- **Activation Group node tooltips + doc comments corrected to
  reference SignalSubsystem rather than WorldState.** Three sites
  carried stale "WorldState" references from an earlier
  implementation that has since migrated to the transient signal
  channel approach: the Activation Group Entry node's input pin
  tooltip (designer-facing), the Activation Group Exit node's pin
  allocation source comment, and the `UActivationGroupSetterNode`
  runtime class doc comment (which still described the migration
  as future-tense after it had completed). Activation Groups
  publish `FQuestActivationGroupTriggeredEvent` on the GroupTag's
  SignalSubsystem channel; Listeners subscribe to that channel.
  Designer-facing tooltip and source documentation now accurately
  describe the publish mechanism. Adopters reading source for
  cross-system bridge patterns (any system can publish on a group's
  tag channel — Setter nodes are one publisher among potentially
  many) see the correct subsystem reference.
- **LinkedQuestline node display fields fall back to the linked
  asset's defaults.** A LinkedQuestline node's `DisplayName` /
  `Description` / `DisplayData` now fall back per-field to the linked
  questline asset's own authored class-default values when the outer
  node leaves them empty. Previously the asset-level defaults were
  silently dropped on the inline path, surfacing only when the
  questline was used at root level. Outer-node authoring still
  overrides per-field where present.
- **Questline asset-level display registration honors an empty
  `DisplayName`.** The runtime registry write for a questline's
  asset-level display data no longer substitutes the asset's short
  name when the authored `DisplayName` is empty — the "empty means
  don't surface this in UI" convention now holds at the questline
  level, matching content nodes. Editor surfaces (outliner, tooltips)
  still show the asset short name for readability; only the runtime
  registry write changed, via a new accessor that returns the raw
  authored field rather than the editor-convenience fallback.

### SimpleUI — Typewriter Text Block expansion

The Typewriter Text widget (introduced in 0.4.0's SimpleUI plugin
spin-up) gains a full set of designer-facing controls for the
dialogue-pacing use cases adopters typically need.

- **Skip controls.** `SkipToEndOfCurrentString` reveals the rest of
  the currently-displaying string immediately and starts the
  configured between-strings dwell. `SkipToNextString` does the same
  but also skips the dwell and advances to the next queued string.
  `SkipAllRemaining` drains the entire queue, firing the Start/End
  event pairs for every skipped string so adopter-side per-string
  telemetry or persistence stays consistent.
- **Pause and resume.** `PauseTypewriter` freezes the typewriter or
  dwell at its current point, saving the remaining timer duration.
  `ResumeTypewriter` picks up exactly where it left off. Useful for
  modal interruptions — open a sub-menu, dialogue pauses; close it,
  dialogue continues from the same character.
- **State queries.** `IsDisplaying` / `IsInDwell` / `IsPaused` /
  `IsIdle` describe the widget's current state for input handlers
  ("is there something to skip?"). `GetCurrentDisplayProgress`
  returns a 0–1 progress value over the currently-displaying string,
  suitable for driving a progress bar or skip-prompt visibility.
- **Queue manipulation.** `InsertTextAt`, `RemoveTextAt`, and
  `ReplaceTextAt` give narrative middleware finer control than the
  existing append / front-of-queue / clear primitives. Index 0
  (the currently-displaying string) interacts cleanly: replacing it
  restarts display with the new content; removing it advances to
  the next queued string.
- **Live-applied configuration.** `SetDisplayDelayMinMax`,
  `SetNextStringDelay`, and `SetUseTypewriterEffect` re-schedule the
  active timer when called mid-display so a designer can speed up,
  slow down, or skip-to-end via property change during playback —
  e.g., the player holding a fast-forward button can scale the
  per-character delay live without waiting for the current
  character's scheduled tick to complete.
- **Paused-state-aware integrations.** All skip functions, queue
  manipulation, and interrupt paths recognize a paused-in-flight
  string as still-active for event-pairing purposes. Aborting a
  paused string via `ClearTextQueue(true)` or interrupt fires its
  pending `OnDisplayStringEnd`; skipping a paused string reveals
  the remainder and advances normally.


---

## [0.4.0] — 2026-05-20 — Architectural Cohesion + Adopter Ergonomics

Where v0.3 began to reveal the shape of the framework, v0.4 fully describes it.

### Component model — Observer / Trigger / Giver linear inheritance

`UQuestObserverComponent` is now the base of a linear inheritance
chain. `UQuestTriggerComponent` inherits Observer's full lifecycle
event surface; `UQuestGiverComponent` inherits both. An actor that
gives quests AND responds to trigger events drops a single Giver
component instead of stacking a Giver plus a separate Observer.

- Tags configured on a derived component (Giver's `QuestTagsToGive`,
  Trigger's `StepTagsToTrigger`) automatically wire up to the
  inherited event surface. You don't author a parallel
  `ObservedTags` map — the component does the bridging for you.
- `UQuestGiverComponent` exposes a single rich-payload
  `OnGiveAvailabilityChanged` delegate, replacing the prior bundle
  of per-event Giver delegates. It fires when the set of offer-able
  or accept-ready quests on this giver changes, carrying a delta
  payload that describes what just became available, unavailable,
  enabled, or disabled. Per-give success and refusal still come
  from the inherited `OnQuestStarted` and `OnQuestGiveBlocked`
  delegates — filter by `GiverActor == GetOwner()` to scope them
  to your giver instance.
- Action APIs widened. `GiveQuest`, `ActivateQuest`, `ResolveQuest`,
  `SetQuestBlocked`, `ClearQuestBlocked`, `StartQuestline`, and the
  Trigger-send entry points all accept context payloads that
  propagate through to outbound lifecycle events. Adopter code can
  attach `Instigator`, `OriginTag`, `OriginChain`, and a custom
  `FInstancedStruct` payload at any write site; downstream
  subscribers receive them as part of the standard `FQuestEventPayload`.

### Path / Outcome architectural separation

Pin-wired prereqs now distinguish *which authored output path* fired
the upstream resolution, not just *which outcome*. Closes a real
prereq-wiring gap where two parallel paths on a content node sharing
the same outcome tag would both satisfy a downstream prereq wired to
just one of them — silently dropping the designer's authored intent.
After this change, wiring a prereq into a specific output pin means
only that pin's path satisfies it.

Underneath, the prereq expression schema gained two new leaf types
and two new authoring nodes built on top of them:

- `Leaf_Path` — emitted by the compiler whenever a prereq is wired
  from a specific output pin on a content node. Satisfies only when
  the source quest resolved through that exact authored path
  (matches the pin's `PathIdentity`, an `FName`). Queries
  `UQuestStateSubsystem::HasResolvedAtPath`.
- `Leaf_Outcome` — context-free outcome leaf. Satisfies when ANY
  quest resolves with the named outcome tag (or any descendant via
  gameplay-tag hierarchy). Queries
  `UQuestStateSubsystem::HasAnyQuestResolvedWith`. Subscribes
  directly on the outcome tag channel (see "Outcome-channel
  publishing" below).

New authoring nodes:

- **Prerequisite Fact Tag** — gates on the presence of any World
  State fact tag. Decoupled from graph topology entirely; lets you
  gate quests on systemic state from anywhere in the project (faction
  reputation, inventory facts, system-level flags) without routing
  it through the quest graph.
- **Prerequisite Outcome** — gates on a context-free outcome tag.
  Satisfied when any quest resolves with the picked outcome, no
  matter which quest produced it. Picker filtered to
  `SimpleQuest.Outcome.*` for ergonomic narrowing.

Both new nodes render with the same visual shape as Prerequisite
Rule Exit — title bar above, inline tag picker on the same row as
the output pin. Tag-picker prereq leaves are now visually consistent
across the three variants.

Quest resolution records (`FQuestResolutionEntry`) and the broadcast
event (`FQuestResolutionRecordedEvent`) both gained a `PathIdentity`
field carrying the source pin's `FName`. The event keeps a 4-arg
constructor for back-compat; new construction sites prefer the 5-arg
form to preserve graph-authored path identity.

### Tag rename propagation through Blueprints and assets

Renaming a quest node or asset in the questline editor now flows
through every `FGameplayTag` reference shape on next compile,
across loaded and unloaded content. Closes a common friction class
where renames would silently break Blueprint subscriptions and
component bindings.

Coverage:
- Property fields on components and actors (`FGameplayTag` or
  `FGameplayTagContainer`).
- K2 node pin defaults in Blueprint graphs — the literal tag values
  authored on `Bind To Quest Event` and similar nodes that store
  tags as pin strings rather than struct values.
- Default values on Blueprint Class Defaults, including private
  (non-`Instance Editable`) variables that don't reload simply by
  reopening the asset.
- Data Assets and Data Tables. Rows in an open Data Table editor
  live-refresh on rename — no need to close and reopen the asset.
- Nested struct fields, including custom structs that wrap or embed
  `FGameplayTag`.
- Adopter custom components and asset types. No inheritance from
  any specific base class required; the framework finds matching
  fields automatically.

Assets that weren't loaded at compile time heal transparently on
next load via Unreal's standard `GameplayTagRedirects` machinery,
and the framework flags them dirty so Save All catches the healed
value to disk. Avoids the usual need to restart the editor to apply
`GameplayTagRedirects`. They are registered and take effect immediately 
on graph compilation.

Authoring-time guardrail: the editor refuses renames that would
collide with another node's current name OR last-compiled identity.
The collision is detected before the rename commits, with a clear
error message — so subscribers never silently migrate to the wrong
node because two nodes briefly shared a name across a compile
boundary.

Compile-time guardrail: any new rename operation that would create a
collision with some prior name in an existing chain of redirects is 
detected at compile time. The prior chain is broken at the point of 
collision and the downstream tag is then connected directly to all
immediate upstream tags, preserving the transitive nature of the 
pre-existing redirect chain, ensuring all tags are accurately redirected.

The compile pipeline batches all rename-redirect writes into a
single end-of-compile pass, so the per-graph **Compile** toolbar
button now runs at parity with the project-wide **Compile All
Questlines** action. No felt-slowness regression on iterative
authoring cycles.

### Activation failure observability

Quest activation refusals are now observable. When an `ActivateQuest`
call refuses — because the tag isn't registered, the quest is
already live, the quest is already waiting on a giver, or the quest
is blocked — `OnQuestActivationFailed` fires on any
`UQuestObserverComponent` subscribed to the quest's tag.

- Per-quest opt-in via the **Observe Activation Failed** checkbox
  on the observer's tag entry (off by default; debug-leaning
  feature most adopters won't need outside diagnostic flows).
- The delegate carries the attempted tag both as a registered
  `FGameplayTag` (when valid) and a raw `FName` (so designers can
  read what was attempted even when the tag isn't registered at
  all), the refusal reason as an `EQuestActivationBlocker` enum,
  and the standard `FQuestEventPayload`.
- Subscriptions bound on a parent tag receive failures from any
  descendant — even when the failed tag isn't in the gameplay tag
  manager. Combined with the raw `FName`, this means a single
  observer bound on `SimpleQuest.Questline.MyArc` can catch
  failures across the whole arc, including typo'd tags that never
  registered to begin with.

### Trigger response surface — per-fire and per-lifecycle feedback

The Trigger Component's outbound surface (`SendTriggerEvent`) now
has a matching inbound feedback surface. Designers wiring trigger
volumes to objectives get response, block, and lifecycle-wrap signals
back without authoring a parallel subscription pipeline.

Three new events with matching delegates on `UQuestTriggerComponent`:

- **`OnQuestTriggerResponded`** — per-fire response from the
  objective. `EQuestTriggerResolution` discriminates `Progress`
  (counter advanced), `Completed` (objective resolved with an
  outcome), and `Refused` (objective received the fire but declined
  to act on it, with a designer-supplied refusal reason tag). Echoes
  the originating fire's `FQuestObjectiveTriggerContext` for own-fire
  scoping.
- **`OnQuestTriggerBlocked`** — per-fire structural block. Fires
  when a trigger reaches a step that's been activated but can't make
  forward progress because of structural blockers (Blocked fact set,
  or unmet prerequisites in `GatesProgression` mode). Carries the
  same `FQuestActivationBlocker[]` payload adopters already handle
  for `OnQuestGiveBlocked` — one translator covers both surfaces.
- **`OnQuestTriggerDeactivated`** — per-lifecycle wrap. Fires once
  per watched step's lifecycle end. `EQuestTriggerEndReason`
  discriminates `Completed` (step completed normally), `Interrupted`
  (step deactivated before completion), and `Manual` (objective
  signaled trigger-side wrap explicitly via the BP-callable below).

Auto-publishes wire Response and Deactivated into the existing
lifecycle flow — adopters using the default flow get
Progress / Completed Responses and Completed / Interrupted
Deactivations for free. Refusal and Manual deactivation are explicit
objective-side operations:

- **`RefuseTrigger(RefusalReason, TriggerContext)`** — new
  Blueprint-callable on `UQuestObjective`. Call from inside
  `TryCompleteObjective` when a trigger fire doesn't satisfy game-
  logic conditions (wrong actor, missing item, wrong phase).
  Publishes a Response event with `Resolution = Refused` and the
  designer-supplied reason tag.
- **`PublishTriggerDeactivation(OutcomeTag, FinalContext)`** —
  new Blueprint-callable on `UQuestObjective`. Call when an
  objective wants to release trigger-side audiences early without
  ending the step — for example, a multi-phase objective that's
  done with one trigger volume's input but isn't yet ready to
  complete.

**Originating-component identity stays framework-stamped.** Each
fire carries a framework-managed pointer to the publishing Trigger
Component that survives any adopter mutation of the payload
(legitimate retargeting of `TriggeredActor` for game logic, etc.).
Response and Blocked deliveries filter via pointer-equality against
this stamp so the publishing component always receives feedback for
its own fires, no matter what the objective does to the payload in
between.

**Attribution auto-forwarding** — `ReportProgress`,
`CompleteObjectiveWithOutcome`, `RefuseTrigger`, and
`PublishTriggerDeactivation` auto-fill `TriggeredActor`, `Instigator`,
and `CustomData` from the originating fire when the adopter omits
them. Adopters can pass explicit context to override per-field; the
framework fills the rest. Eliminates the silent-failure mode where a
missing `TriggeredActor` in an adopter's
`CompleteObjectiveWithOutcome` call would cause downstream subscriber
filters to silently reject the Response event.

**Coverage of the `GatesProgression` silent-ignore.** Steps with
`EPrerequisiteGateMode::GatesProgression` previously dropped trigger
fires silently when prerequisites were unmet. The framework now
publishes `FQuestTriggerBlockedEvent` with the unsatisfied leaf tags
in that case, so trigger-side UI can react to "you need to satisfy
X first" without authoring its own prereq monitoring.

`FQuestObjectiveTriggered` renamed to `FQuestTriggerFiredEvent` for
naming consistency with the rest of the Quest Trigger event family.
Existing assets and Blueprint references heal via `StructRedirects`
on next load; no manual migration required.

### Outcome-channel event publishing

Quest resolutions and entries now publish on the outcome tag channel
in addition to the canonical quest channel. Subscribers can bind
directly to an outcome tag (e.g., `SimpleQuest.Outcome.Victory`) and
receive every resolution that matches — across all quests, with the
gameplay-tag hierarchy walk handled by the signal bus.

Useful for systems that key off outcomes rather than quests:
achievement trackers, reputation systems, telemetry, audio cue
layers. Replaces the per-quest subscribe-and-filter pattern with a
direct subscribe on the outcome itself.

Signal bus deduplication means subscribers bound on both the quest channel
AND the outcome channel still get exactly one callback per logical
resolution event.

### `FSignalEventBase` marker struct

A bare marker base in SimpleCore that all signal-bus event structs
inherit from. Doesn't add fields or behavior — the bus's runtime
contract still admits any USTRUCT — but provides:

- A canonical compile-time concept (`CSignalEvent`) for template
  constraints on event-handling APIs.
- A meta-struct filter target for Blueprint picker UX (used by the
  Subscribe Message Of Type node, below).

SimpleQuest's `FQuestEventBase` now derives from `FSignalEventBase`,
so all quest lifecycle events flow through the picker filter
naturally. Adopters can derive their own event structs from
`FSignalEventBase` to get the same picker integration.

### Blueprint Subscribe nodes

The signal bus's `SubscribeMessage` is now Blueprint-callable via
two nodes on `USimpleCoreBlueprintLibrary`:

- **Subscribe Message** — untyped variant. Receives every event
  published on the channel as an `FInstancedStruct` payload.
  Branch on the payload's identity inside the handler.
- **Subscribe Message Of Type** — typed-filter variant. Pass a
  `UScriptStruct*` for the payload type; only events matching that
  type (or a derived type) fire the handler. Removes the "is this
  the event I care about?" branch when you only care about one
  event shape on a busy channel.

The **Payload Type** picker on Subscribe Message Of Type is filtered
to descendants of `FSignalEventBase`, narrowing the dropdown to
event-shaped structs only rather than every USTRUCT in the project.

Pairs with **Unsubscribe Listener** (also new this release) for
single-call teardown — call from `EndPlay` and the bus clears every
subscription this listener registered.

### Signal bus convenience

`USignalSubsystem` (the gameplay-tag-routed event bus underlying
all framework event routing) gains an
`UnsubscribeListener(UObject* Listener)` convenience method. One
call from your subscriber's `EndPlay` or `BeginDestroy` clears
every subscription that listener registered, across every channel.
Replaces the per-(channel, handle) tracking pattern previously
required for clean teardown.

- Exposed to Blueprint via `USimpleCoreBlueprintLibrary::UnsubscribeListener`.
  Drop the **Unsubscribe Listener** node in your actor's `EndPlay`
  and wire `self` to the Listener pin (the WorldContext pin
  auto-fills).
- Quest components (`UQuestObserverComponent`,
  `UQuestTriggerComponent`, `UQuestGiverComponent`) now use this
  hook automatically — they clean themselves up on destruction
  without the bus accumulating stale subscriber records from
  departed actors over a long session.

### Per-channel log verbosity

`LogSimpleQuest` splits into five categories so you can dial each
concern independently. The previous all-or-nothing pattern (compile
firehose drowning the gameplay trace, or gameplay trace burying
the compile diagnostics) goes away.

| Channel | Coverage |
|---|---|
| `LogSimpleQuest` | Module startup, settings, debug overlay, anything not covered below |
| `LogSimpleQuestActivation` | Quest activation flow — starts, chain advancement, deactivation |
| `LogSimpleQuestSubscription` | Component and Blueprint subscriptions; catch-up event delivery |
| `LogSimpleQuestCompiler` | Graph compile output, native tag registration, tag rename propagation |
| `LogSimpleQuestState` | Quest history recording — resolutions, entries, tag registrations |

Set verbosity per channel under **Project Settings → Plugins →
Simple Quest → Logging** (or **Simple Core** for `LogSimpleCore`).
Changes apply live — no editor restart, no `DefaultEngine.ini`
edit. Values persist across sessions automatically.

### Settings page reorganization

Project Settings is split into three pages, sorted by audience.

- **Project Settings → Plugins → Simple Quest** — quest manager
  class designation and the five log verbosity dials. The adopter
  surface.
- **Project Settings → Plugins → Simple Core** — verbosity dial
  for `LogSimpleCore`. Separate page so SimpleCore stays usable
  standalone for projects that don't pull in SimpleQuest.
- **Editor Preferences → Plugins → Simple Quest Visuals** —
  wire, pin, node title, and debug-highlight colors used by the
  questline graph editor. Per-developer (saved to local Editor
  Preferences, not source-controlled).

The previous single Project Settings page bundled colors alongside
the adopter knobs; colors are out of that surface entirely now so
first-impression scanning stays focused on what adopters actually
configure.

### Block + deactivate convenience

The graph-driven `SetBlocked` node has had an **Also Deactivate
Targets** toggle for a while — when checked, blocking a quest also
deactivates it in the same authored step. That convenience now
exists for external callers too: `FQuestBlockRequestEvent` and the
Blueprint-callable **Set Quest Blocked** node both accept an
optional `bAlsoDeactivate` flag (default off — Block and
Deactivate stay separate concerns by default).

When checked, the framework fires the deactivate request alongside
the block — even if the quest was already blocked. So a quest
that's blocked but still live can be deactivated by the same call
that would have been a no-op on the block side alone.

### Electronic Nodes integration — stock 5.7+ marketplace plugin

The Electronic Nodes (EN) visual integration that styles questline
graph wires now uses the stock marketplace EN plugin on UE 5.7+. The
previously-required EN fork is no longer needed; adopters install
EN from the marketplace and the visual layer activates automatically
when the plugin is enabled in their project.

Behavior matrix:

- **UE 5.7+ with EN installed and enabled** → integration loads and
  renders dashed prerequisite wires across all EN wire styles
  (Default, Manhattan, Subway), through knot chains, with stable
  visual behavior under node drag.
- **UE 5.7+ without EN** → integration inert, framework otherwise
  unaffected.
- **UE 5.6 (any EN state)** → integration is gated off entirely.
  EN's 5.6 release predates the spline-rendering hook needed for
  the dash effect, so the framework runs cleanly without the EN
  visual layer on 5.6. All other framework functionality works
  identically on 5.6 and 5.7+.

The integration hooks `FENConnectionDrawingPolicy::MakeDrawSpline`
(introduced in EN's 5.7 release) and overlays a dashed-rendering
pass for wires entering a Prerequisites input. Knot-traversed prereq
chains are detected via the existing schema mixin's topology walk —
prereqs routed through one or more knots still dash correctly.

### Cleanups

- Older transitional outcome tag prefixes (`Quest.Outcome.*` from
  pre-0.4.0 and a short-lived `SimpleQuest.QuestOutcome.*` from
  mid-0.4.0 development) no longer have runtime fallback handling.
  The `GameplayTagRedirects` entries that migrate them to the
  canonical `SimpleQuest.Outcome.*` form remain in place, so
  upgrade migration still works transparently — adopters with
  older content rely on the standard redirect chain rather than
  special-case detection logic.
- Internal cleanup: the unused `FQuestTagComposer::MakeEntryPathFact`
  helper deleted (no public-API impact).


### Tag namespace migration table

Six namespace roots migrated. The 0.4.0 cycle landed the move in
two stages — an initial consolidation under `SimpleQuest.*` that
kept "Quest" as a secondary prefix, then a follow-up pass that
trimmed the redundant "Quest" substring and renamed the identity
prefix to "Questline" (matching the `UQuestlineGraph` asset
class — the prior "Quest" identity was misleading since Steps
and Prereq Rules also lived under it). Adopters of pre-0.4.0
content get redirects for both stages, so migration is one-shot
regardless of which intermediate state the content was authored
against.

| Was (pre-0.4.0) | Final (0.4.0) |
|---|---|
| `Quest.*` (quest identifiers) | `SimpleQuest.Questline.*` |
| `Quest.Outcome.*` (named outcomes) | `SimpleQuest.Outcome.*` *(promoted out of Quest — outcomes are decorators, not lifecycle events)* |
| `QuestState.*` (state facts) | `SimpleQuest.State.*` |
| `QuestPrereqRule.*` | `SimpleQuest.PrereqRule.*` |
| `QuestActivationGroup.*` | `SimpleQuest.ActivationGroup.*` |
| `Quest.Channel.*` (signal-bus channels) | `SimpleQuest.Channel.*` |

Resulting authored tag shapes:

```
SimpleQuest.Questline.MyAsset.Step1
SimpleQuest.State.MyAsset.Step1.Live
SimpleQuest.Outcome.Combat.Victory
SimpleQuest.PrereqRule.MyRule
SimpleQuest.ActivationGroup.MyGroup
SimpleQuest.Channel.Given
```

A comprehensive `GameplayTagRedirects` block in
`Config/DefaultGameplayTags.ini` covers every namespace root and
every seeded child tag. Adopter projects upgrading from pre-0.4.0
content don't need to manually rewire any tag pickers — the
redirect chain rewrites old tag references on asset load and
persists the new namespace on next save. Blueprint Class Default
references and other property-stored tag fields heal automatically;
questline asset internals heal via **Compile All Questlines** from
the editor's main menu. The pre-flight and post-flight stale-tag
scans verified byte-identical results across the migration,
confirming the redirect chain caught every reference.

Also fixed in this pass: a pre-existing bug where prerequisites
authored on LinkedQuestline nodes never made it into the compiled
runtime data. Prereq gating on LinkedQuestline nodes now works as
designers expect on next compile.

### Added

#### `SimpleQuest.*` namespace as the new tag tree root

Every plugin-introduced gameplay tag now lives under a single
`SimpleQuest.*` parent. Picker filters scope correctly to the new
tree by category — for example, `Categories="SimpleQuest.Outcome"`
on an outcome-tag UPROPERTY narrows the picker to authored outcome
tags only.

Compiler-emitted tag shapes (the runtime addresses the framework
routes events through):

- Node identifiers: `SimpleQuest.Questline.<QuestlineID>.<NodeName>`
- State facts: `SimpleQuest.State.<...>.Live` /
  `.Completed` / `.PendingGiver` / `.Deactivated` / `.Blocked`
- Per-node outcome facts: `SimpleQuest.State.<...>.Outcome.<leaf>`

#### Namespace finalization — secondary prefixes slimmed
After the initial `SimpleQuest.*` consolidation, a follow-up pass
dropped the redundant `Quest` substring from secondary prefixes and
renamed the identity prefix to `Questline` (matching `UQuestlineGraph`
the asset class — the prior `Quest` identity was misleading since
Steps and Prereq Rules lived under it too).

- Tag picker filter scopes updated to the new shape (e.g. designers
  now author against `Categories="SimpleQuest.Outcome"` rather than
  `Categories="SimpleQuest.QuestOutcome"`).
- C++ constant identifiers are unchanged — only the tag string
  values they map to. `Tag_Channel_QuestGiven` still refers to the
  same constant; its value is now `SimpleQuest.Channel.Given` rather
  than `SimpleQuest.QuestChannel.Given`. Existing source references
  compile and resolve transparently.
- Why this matters: the doubled `Quest` substring was visual noise
  in the tag picker — every leaf showed up under a `Quest.Quest...`
  path. The trimmed namespace reads cleanly for common-node
  authoring.

#### `GameplayTagRedirects` block for pre-0.4.0 migration

The project's `Config/DefaultGameplayTags.ini` ships with a
comprehensive `GameplayTagRedirects` section that migrates every
pre-0.4.0 namespace root and every seeded child tag to the final
`SimpleQuest.*` shape. Unreal's gameplay tag redirects match by
exact tag string (not by prefix), so each migrated tag gets its
own explicit entry. C++-defined channels and example outcomes are
also redirected explicitly — defensive coverage for any external
Blueprint that referenced them by string literal before the rename.

#### Compile-time guards against stale Asset Registry metadata
The compiler skips empty / `None` tag entries during native tag
registration, preventing junk entries from accumulating in
`CompiledTags.ini` when stale Asset Registry data carries malformed
tag names. Transitional safeguards also accept the legacy
`Quest.Outcome.*` prefix during compile so projects upgrading from
pre-0.4.0 content don't see compile-time noise before they recompile
their authored assets.

#### Quest event lifecycle redesign

The lifecycle event vocabulary expands to distinguish "this quest is
offerable" from "this quest is actually startable right now" — and
adds first-class refusal events so adopters can build "locked icon"
and "go talk to the innkeeper" UI without writing query boilerplate.

- **`FQuestActivatedEvent`** — fires once per giver-gated quest the
  moment its activation wire arrives. Always fires regardless of
  prerequisite state. The carried `FQuestPrereqStatus` payload
  reports overall satisfaction plus a per-condition breakdown, so
  designer-side UI can show a locked-icon indicator with concrete
  "what's missing" detail. Non-giver quests skip this event and
  proceed straight to `FQuestStartedEvent`.
- **`FQuestEnabledEvent`** — fires when a quest becomes truly
  accept-ready (both activated AND prerequisites satisfy). Fires
  the same tick as `Activated` if prereqs were already met, or
  later when the relevant facts flip. Pairs naturally with the
  "don't show give-UI until prereqs are fulfilled" pattern.
- **`FQuestDisabledEvent`** — symmetric partner to `Enabled`,
  fires when a previously-enabled quest returns to non-ready
  state (rare; covers NOT-prereq edge cases where a fact unsets
  after satisfying the expression).
- **`FQuestGiveBlockedEvent`** — refusal response when an attempted
  give fails. Carries a structured array of `FQuestActivationBlocker`
  entries (one per reason the quest currently isn't startable) plus
  the giver actor that initiated the attempt. Global subscribers
  (debug overlays, telemetry, party-shared UI) can opt in to this
  channel without coupling to the give-side flow.
- **`FQuestActivationBlocker`** — structured "why can't this start"
  entry. `EQuestActivationBlocker` enum reasons: `PrereqUnmet`
  (with the unsatisfied condition tags listed), `Blocked`,
  `AlreadyLive`, `NotPendingGiver`, `UnknownQuest`.
- **`FQuestPrereqStatus` / `FQuestPrereqLeafStatus`** — prerequisite
  snapshot structures. `FQuestPrereqStatus` reports overall
  satisfaction; the per-leaf array reports which individual
  conditions evaluated true or false. Available wherever an event
  payload carries it, and queryable via `GetQuestPrereqStatus` on
  the state subsystem.
- **`GiverActor` field on `FQuestStartedEvent`** — giver-initiated
  quests carry the offering actor in their start event payload so
  subscribers can correlate which NPC kicked off the chain.
  Catch-up subscribers receive the same field by reading it from
  the quest history records (see two-layer state below).

#### Manager / state subsystem split

Quest state read access moves out of the manager subsystem onto a
new public read API, matching how `UWorldStateSubsystem` works on
the SimpleCore side.

- **`UQuestStateSubsystem`** (renamed from `UQuestResolutionSubsystem`).
  The naming convention — `...StateSubsystem` — signals "externally
  accessible fact registry with potentially limited write access"
  across the suite. Future suite plugins (dialogue, progression)
  will follow the same convention for their own state queries.
- **`QueryQuestActivationBlockers(QuestTag)`** — Blueprint-callable
  query returning an array of `FQuestActivationBlocker` entries.
  Empty array means the quest is currently startable; non-empty
  lists every distinct reason it isn't. Same underlying logic
  feeds this query and the `FQuestGiveBlockedEvent` refusal
  publication, so synchronous query and reactive event paths can
  never drift apart.
- **`GetQuestPrereqStatus(QuestTag)`** — Blueprint-callable accessor
  for the prerequisite snapshot recorded at activation time.
- All writes still flow through `UQuestManagerSubsystem`. The state
  subsystem is read-only from adopter code; the manager owns the
  black-box write surface.

#### `UQuestGiverComponent` lifecycle event surface

`UQuestGiverComponent` initially exposed six per-event delegates
matching the new lifecycle granularity (`OnQuestActivated`,
`OnQuestEnabled`, `OnQuestDisabled`, `OnQuestStarted`,
`OnQuestDeactivated`, `OnQuestGiveBlocked`). The late-0.4.0 sprint
later consolidated these into a single `OnGiveAvailabilityChanged`
delegate carrying a delta payload (see **Late 0.4.0 sprint** above
for the final shape). Per-give success and refusal notifications
come from the inherited `UQuestObserverComponent` delegates with
`GiverActor == GetOwner()` filtering.

- **`ActivatedQuestTags`** read-only container on the component,
  parallel to `EnabledQuestTags`, surfacing the proactive set
  ("which of my quests could be offered if their prereqs were met")
  for UI iteration.
- **`QueryActivationBlockers(QuestTag)`** convenience method on
  the component that delegates to `UQuestStateSubsystem`.

#### `Bind To Quest Event` — full lifecycle exposure with per-instance pin control

The async Blueprint node now exposes the full lifecycle event surface
with per-placement pin customization, so designers can configure each
instance to listen to only the events they care about.

- **9 lifecycle event pins** in lifecycle order: `On Activated`,
  `On Enabled`, `On Give Blocked`, `On Started`, `On Progress`,
  `On Completed`, `On Deactivated`, `On Blocked`. Plus the always-
  present `Subscription` reference output.
- **Per-instance pin toggling** via the node's right-click context
  menu, grouped into Offer / Run / End sub-sections by lifecycle
  phase. A node that only listens for `On Completed` shows just
  that pin; toggling pins off and back on preserves existing wire
  connections by name.
- **Subscription cost matches exposure** — a node with only
  `On Started` exposed only subscribes to that event. No extra
  delegate bindings for events you don't use.
- The proxy reference output pin renames from `AsyncTask` to
  `Subscription` (existing nodes orphan the old wire on first
  reload — minor migration cost).
- Outcome / prerequisite / blocker / giver actor pins appear
  whenever at least one relevant lifecycle pin is exposed, so they
  remain discoverable regardless of which subset of events you've
  enabled.
- Pin tooltips rewritten to Unreal's standard Pin Label / Type
  Description / Description format for consistency with engine
  Blueprint conventions.

#### Two-layer state pattern — quest history records

Per-resolution outcome detail and per-cascade entry attribution move
out of the World State boolean-fact surface and into queryable
rich-record registries on `UQuestStateSubsystem`. World State still
answers "did this quest happen?" with boolean facts; the state
subsystem now answers "with what specific outcomes, on which entry,
from where in the cascade?" with structured records.

- **`HasResolvedWith(QuestTag, OutcomeTag)`** and
  **`HasEnteredWith(QuestTag, OutcomeTag)`** — Blueprint-callable
  predicate queries against the records. The existing
  `IsQuestResolvedWith` library function routes through the new
  query so adopter Blueprints keep working unchanged.
- **`FQuestResolutionRecord`** and **`FQuestEntryRecord`** —
  append-only per-quest history. Each entry carries timestamps,
  and for entries the source quest and incoming outcome that
  caused the activation (information the prior boolean-fact
  representation couldn't preserve).
- **`FQuestResolutionRecordedEvent`** and **`FQuestEntryRecordedEvent`**
  broadcast on the quest's tag channel on each record write.
  Pre-flight for save/load (0.5.0) and the upcoming Quest State
  inspector view.
- Prerequisite expressions can now branch on entry-pin vs
  outcome-pin distinctions — runtime evaluation dispatches to the
  matching query and per-condition subscriptions hook the matching
  event channel.

#### Container vs Step state model split

Quest container nodes (the parent grouping shape) and Step nodes
(the running-and-completing unit) now play distinct roles in the
lifecycle. Container Live state is **derived** from inner Step
state — a container is Live if any of its Steps are Live, and
transitions back to non-Live when all its Steps finish. Steps own
intrinsic state; containers reflect their contents.

This closes a class of inconsistencies where re-activating a partly-
complete container would behave erratically. Activating a container
whose inner Steps are mixed-state now routes through the activation
cascade normally, with per-Step idempotency guards preventing
already-Live Steps from re-running. Loop-back wires, fan-in
patterns, and external re-activation all behave consistently.

- **`IsStepNode()` / `IsContainerNode()`** virtual predicates on
  `UQuestNodeBase` distinguish the two roles. Most adopter custom
  nodes won't need to override these — the framework's default
  Quest and Step classes set the right values.
- **Path-aware giver gate** — when a quest container has a giver
  on one of its activation pins, the gate now considers which
  Steps that specific pin actually reaches. If those Steps are
  already Live (the player is already on this path), the gate
  skips — there's no work for the giver to enable.
- The previous `EQuestActivationBlocker::AlreadyLive` reason now
  only reports for Step nodes (containers handle Live re-entry
  via the derivation model above). The unused `Deactivated`
  blocker value is removed; the activation flow clears that
  state on entry, so reporting it as a blocker was contradictory.

#### Hierarchical catch-up parity + richer quest history snapshots

Catch-up for late subscribers now matches live subscription
semantics. Subscribing on a parent tag (e.g.
`SimpleQuest.Questline.MyArc`) fans out catch-up across every
descendant tag that has any recorded history — mirroring how the
live bus delivers descendant events to parent subscribers.
Previously, parent-prefix subscriptions only received catch-up if
the literal subscribed tag had recorded state; descendants with
recorded history were invisible at bind time.

The history records themselves expand to carry the full activation
context at start time — sufficient for save/load (0.5.0) to
reconstitute live questline state from the registry alone.

- Every Quest start now writes a history entry containing how it
  was activated (giver-gate / cascade / external API / initial
  entry), the actor that initiated it (when giver-gated), and the
  merged-final activation parameters delivered to the objective
  (target actors / classes, element counts, origin tag and chain,
  custom payload).
- **`UQuestStateSubsystem::GetQuestTagsUnderPrefix(Prefix)`** —
  Blueprint-callable. Returns every quest tag the manager has
  registered this session that matches or descends from the given
  prefix. The catch-up fan-out uses this; adopters can call it
  directly for UI work that needs the same "what quests exist
  under this arc?" answer.
- **`IsKnownQuestTag(QuestTag)`** and **`GetKnownQuestTagCount()`** —
  companion predicates for adopter code that needs to check tag
  registration before issuing queries.
- **Per-field history accessors** on `UQuestStateSubsystem`:
  `GetLastGiverActor`, `GetLastActivationProvenance`,
  `GetLastActivationParamsSnapshot`, `GetLastPathIdentity`.
  Blueprint-callable; each returns data from the most recent
  recorded entry for the given quest.
- **Quest State Facts Panel — new columns** on the Entries tab:
  `Provenance`, `Giver`, `Path`. Sortable, included in the
  substring filter, gated to skip filtering on unpopulated values
  so a designer-authored "None" tag retains literal meaning when
  typed.

#### Plugin tag travel — zero-config adoption

Compiled and authored tags now ship with the plugin rather than the
project. Adopters copying the plugin folder into a fresh project
inherit the demo's compiled tags and the framework's default tag set
automatically — no manual tag registration required.

- Compiled tags persist to `Plugins/SimpleQuest/Config/Tags/SimpleQuestCompiledTags.ini`.
  Existing adopters with the prior project-side path get an
  automatic cleanup of the old file on next editor launch.
- The framework's default authored tag set (example activation
  groups, prereq rule groups, and named outcomes the demo content
  references) ships in
  `Plugins/SimpleQuest/Config/Tags/SimpleQuestAuthoredTags.ini`.
  Registered at module startup via Unreal's native gameplay tag
  registration hook.
- `GameplayTagRedirects` for pre-0.4.0 content migration stay in
  the project's `Config/DefaultGameplayTags.ini` rather than the
  plugin — Unreal needs redirects available at engine boot, which
  happens before plugin configs load. Fresh adopters never see
  these redirects; they're provided as a reference for projects
  upgrading from pre-0.4.0 content.

#### UE 5.7 compatibility verified

Build target settings now use the auto-tracking
`BuildSettingsVersion.Latest` sentinel, which resolves to the
appropriate version under both UE 5.6 and UE 5.7 without
hardcoding a version-tied value. UE 5.6 stays the primary target;
UE 5.7 pull-forward verified via full build and PIE walkthrough on
demo content with no other source changes required.

#### Internal — compiler + runtime infrastructure refactors

Implementation cleanup that doesn't change adopter-visible behavior
but simplifies internal extension points:

- **Prerequisite expression construction** unified onto a single
  builder API with one entry point per leaf kind. Adding a new
  prerequisite leaf type (a new way for prereqs to check facts)
  is now a one-line addition in three places (builder, evaluator,
  subscription dispatch) rather than a multi-site refactor.
- **`FQuestTagComposer`** centralizes every tag namespace prefix,
  compose / decompose helper, and tag-kind classifier. Adopters
  who want to author their own tag-aware extensions (for example,
  custom save/load that filters by tag kind) can use this class's
  public methods rather than re-implementing the namespace logic.

### Changed

Tag namespace consolidation flows through every authored tag-picker
filter, every compiler-emitted tag composition, and every internal
state-fact-handling code path — adopters with pre-0.4.0 content rely
on the `GameplayTagRedirects` to translate references transparently
on load; adopters authoring fresh content target the final
`SimpleQuest.*` namespace directly.

#### Active → Live state rename

The "running" state of a quest is now called **Live** instead of
**Active** across the framework. This frees the word "activation"
to mean "the moment of becoming offerable" (the new
`FQuestActivatedEvent`), which is distinct from "the moment of
running" (the existing `FQuestStartedEvent`). "Live" is also a
natural metaphor for a node in a graph — a live wire carries
current.

Affected adopter-facing surfaces:
- World State fact tags: `SimpleQuest.State.<X>.Active` →
  `SimpleQuest.State.<X>.Live`.
- `USimpleQuestBlueprintLibrary::IsQuestActive` → `IsQuestLive`.
- `UQuestStep::ActiveObjective` field → `LiveObjective`; matching
  `GetActiveObjective` accessor → `GetLiveObjective`.
- `EQuestNodeDebugState::Active` enum value → `::Live`.

Internal-only renames (no adopter impact) covered the manager's
write methods and editor debug enums for consistency.

#### State subsystem rename + read API split

- **`UQuestResolutionSubsystem` → `UQuestStateSubsystem`.** The
  rename signals "externally accessible fact registry with limited
  write access" — read API public for adopter queries, write API
  reserved to the manager. Mirrors `UWorldStateSubsystem` for
  consistency across the suite. Future suite plugins (dialogue,
  progression) will follow the same `...StateSubsystem` convention.
- `UQuestManagerSubsystem` no longer has a public read API.
  Adopters query the state subsystem instead for resolution
  records, prerequisite status, and activation blockers. The
  manager is a write-only orchestrator from adopter code.
- **`FQuestEnabledEvent` semantic refinement** — fires when a
  quest becomes truly accept-ready (activated AND prerequisites
  satisfied) rather than on first wire arrival. The "first wire
  arrival" semantics move to the new `FQuestActivatedEvent`.
  Adopters who used `OnEnabled` as their "first notice" hook
  should rewire to `OnActivated`.

#### Plugin visual defaults travel with the plugin

Wire, pin, and node color defaults now ship in the plugin's own
config rather than the project's. Adopters copying the plugin
folder into a fresh project inherit the maintainer's color choices
automatically; project-level overrides still work normally.

### Fixed

- **Prerequisites on LinkedQuestline nodes were silently ignored at
  runtime.** A pre-existing compiler bug surfaced during 0.4.0
  testing: prereq expressions authored on LinkedQuestline nodes
  never made it into the compiled runtime data, so the runtime
  treated every LinkedQuestline node as having no prereqs. The
  compile pipeline now populates the prereq expression for
  LinkedQuestline nodes correctly; existing assets pick up the
  fix on next compile.

- **Giver-gated quests bypassed prerequisite evaluation entirely.**
  Three independent runtime paths collectively skipped prereq
  checks for giver-gated quests, so a quest's giver would offer
  it even when prereqs were unmet. The lifecycle redesign closes
  this gap structurally: the giver lights up immediately on first
  wire arrival regardless of prereq state (via the new
  `FQuestActivatedEvent` carrying the prereq snapshot), and
  acceptance is the gate that protects "started" — the manager
  refuses give attempts when blockers exist and publishes
  `FQuestGiveBlockedEvent` with the structured reason, rather than
  silently starting the quest.

### Removed

- **`UQuestManagerSubsystem::InitialQuestlines` array and
  `StartInitialQuests` event — adopter migration required (breaking
  change).** The startup pathway that drove questline activation
  via designer-configured arrays on a Blueprint subclass of the
  manager is gone. Adopters now drive activation exclusively
  through `Start Questline` from any startup hook of their
  choice — player pawn `BeginPlay`, GameMode `BeginPlay`, a custom
  GameInstance subsystem, a dialogue trigger, save/load
  rehydration. One pattern serves static startup, procedural
  orchestration, and dynamic activation alike.

  `UQuestManagerSubsystem` is no longer abstract — the native
  class auto-instantiates by default. Adopters who want to
  customize manager behavior subclass it and designate the
  subclass under **Project Settings → Plugins → Simple Quest →
  Quest Manager**. The default (empty / native class) works
  without any configuration.

  **Migration:** move your project's startup questline list from
  the manager Blueprint's `InitialQuestlines` array to a
  `BeginPlay` handler that calls `Start Questline` per entry. The
  plugin's demo content shows the recommended pattern
  (`BP_QuestPlayerExample::BeginPlay → Start Questline(QL_Main)`).
  The previous demo's `BP_QuestManagerDemo` Blueprint is removed;
  the demo now runs against the native manager class via the
  default-empty `QuestManagerClass` setting.

  Side benefit: the legacy "BP recompile during PIE crashes the
  editor" failure mode common when adopters subclass the manager
  in Blueprints no longer affects projects that use the native
  class. Adopters who do subclass the manager in C++ aren't
  affected; the crash specifically came from the Blueprint
  reinstancing path under PIE.

### Known Limitations

- **Inert legacy tag string fragments persist in some questline
  `.uasset` binaries.** Functionally harmless — the compiled tag
  registry and runtime tag manager are both fully migrated to the
  `SimpleQuest.*` namespace, and clean-test-project verification
  (dropping the plugin folder into a fresh project) confirms the
  demo runs zero-config. The leftover bytes appear in stale string
  tables inside `.uasset` binaries because Unreal's asset
  serialization sometimes appends rather than replaces. They show
  up in raw `grep` results but don't affect runtime behavior, and
  natural authoring activity compresses them out over time.

- **GitHub "Download ZIP" produces broken assets.** This repository
  uses Git LFS for `.uasset` and `.umap` binaries. GitHub's archive
  endpoint (the green "Code → Download ZIP" button) doesn't resolve
  LFS pointers — the download contains ~130-byte stub files instead
  of the real binaries. Clone with `git-lfs` installed, or use a
  Release-based artifact once those land. See the README's
  Installation section.

### Internal — namespace audit playbook

For maintainers performing future namespace operations: grep for
`UE_DEFINE_GAMEPLAY_TAG` macros explicitly (not just string
literals) and for length-dependent string-strip operations near
tag handling. Both classes of site were missed during the initial
0.4.0 audit and surfaced as user-visible breakage; the audit
playbook now lists both as required checks.

---

## [0.3.5] — 2026-04-25 — Stale Quest Tags Polish

A polish pass on the Stale Quest Tags panel that shipped a few hours
earlier in 0.3.4, plus designer-facing log clarity improvements across
`BindToQuestEvent`, the resolution subsystem, and the panel's own UX
failure paths. The panel gains **multi-row mass-clear** with a per-
source confirmation breakdown and atomic undo (single transaction
wraps the batch), a **sortable + filterable Level column** with per-
source semantics, and **near-instant undo** on cleared instance
entries — was multi-second on Full Project Scan history; now sub-
millisecond regardless of scan history. The Refresh button is
renamed **Scan Loaded** for symmetric pairing with Full Project Scan,
and the Full Project Scan progress bar now advances on completion
instead of jumping to 100% before the work begins.

### Added

#### Stale Quest Tags panel — multi-row mass-clear
- **Multi-row selection** (`ESelectionMode::Multi`) on the SListView.
  Standard Ctrl+Click / Shift+Click multi-select gestures
- New header button **"Clear Selected (N)"** with live label binding
  on `ListView->GetNumItemsSelected()` and `IsEnabled` bound to the
  same count. Disabled when nothing is selected
- Confirmation dialog with **per-source breakdown**: shows count of
  Loaded / BP CDO / Unloaded entries in the selection plus the
  number of unique packages affected, before any mutation
- **Single `FScopedTransaction`** wraps the entire batch — Ctrl+Z
  restores all Loaded + Unloaded clears as one atomic operation
- `ClearOneEntry` helper extracted from `HandleClearClicked` so
  single-row and bulk paths share the source-specific dirty-resolution
  logic (Loaded → `MarkPackageDirty` on actor; BP CDO → outer-chain
  walk to UBlueprint + `MarkBlueprintAsModified`; Unloaded →
  `MarkPackageDirty` on the unloaded-level actor)

#### Stale Quest Tags panel — Level column
- New sortable + filterable **Level** column between Source and
  Actor (140px fixed width)
- Per-source display: leaf umap name (via `FPackageName::GetShortName`)
  with full-path tooltip on hover for Loaded / Unloaded entries; em-
  dash `—` with muted color and "Not applicable" tooltip for BP CDO
  entries (BP defaults aren't level-bound)
- Underlying sort/filter value is the full umap path for Loaded /
  Unloaded and empty for BP CDO — typing partial path text matches
  level rows but never matches BP CDO rows; em-dash entries cluster
  at one end of any Level sort
- Backend reuses `FStaleQuestTagEntry::PackagePath` (already populated
  for all three sources by the Tier 2 scanner); no schema change needed

#### Stale Quest Tags panel — fast PostUndo via per-actor targeted rescan
- New `ActorsTouchedByClear` map (per-actor `Source` + `PackagePath`)
  populated on every Clear (single + bulk). BP CDO entries opt out —
  their "actor" is a CDO, not a level instance
- New `UpdateFromAffectedActors` method drops `AllEntries` for tracked
  actors then re-emits via `ScanActorForStaleTags`
- `PostUndo` / `PostRedo` call `UpdateFromAffectedActors` instead of
  `Refresh(LastScope)`. Net effect: undo of a cleared instance entry
  is now sub-millisecond regardless of `LastScope`. Sibling entries
  on the same actor are preserved automatically because the rescan
  emits all stale tags fresh with valid weak ptrs

#### Stale Quest Tags panel — designer-visible BP CDO permanence warnings
- **Per-row Clear tooltip** on BP CDO entries calls out "Cannot be
  undone — the mutation propagates permanently to the Blueprint's
  class state. Use the Blueprint editor to manually re-add the tag if
  needed."
- **Clear Selected (N) header button tooltip** distinguishes Loaded /
  Unloaded undo (Ctrl+Z works, single transaction wraps the batch)
  from BP CDO permanence (Ctrl+Z is a no-op for those rows)
- **Confirmation dialog** conditionally appends a `[Warning]` block
  when the selection contains any BP CDO entries — clean dialog
  otherwise so the warning isn't always present

#### `FSimpleQuestEditorUtilities::ScanActorForStaleTags` (new public utility)
- Promoted from anonymous-namespace helper to public static method
  on `FSimpleQuestEditorUtilities`. Walks an actor's components,
  dispatches by component type (Giver / Target / Observer), emits
  one `FStaleQuestTagEntry` per stale tag found. Useful for any
  targeted recovery / scan flow that wants to re-derive entries
  for a specific actor without re-walking the entire project

### Changed

- **"Refresh" button renamed "Scan Loaded"** for symmetric pairing
  with Full Project Scan. Method renamed `HandleRefreshClicked` →
  `HandleScanLoadedClicked` for internal consistency. Tooltip
  clarifies the Tier-1 scope and references Full Project Scan as
  the alternative
- **Slow-task progress bar** in Full Project Scan now advances on
  completion (`SlowTask.EnterProgressFrame(1.f)` moved to after
  `Refresh`) instead of jumping to 100% before the scan begins.
  UE's secondary asset-loading bar continues to show real-time
  progress during sync-loads
- **`UQuestResolutionSubsystem` resolution-recording log** promoted
  Verbose → Log. Quest resolution is a high-signal event; designers
  debugging quest flow now see "recorded" entries in the Output Log
  without enabling Verbose
- **`SStaleQuestTagsPanel` actor-not-found-post-load log** promoted
  Verbose → Log with more actionable wording: "actor may have been
  renamed or removed since the scan." Class-prefix added for
  consistency with other panel logs
- **`UQuestEventSubscription` subsystem-resolution failure Warning**
  gained a "Common causes:" hint — `BindToQuestEvent` fired pre-init,
  or the `WorldContextObject` pin is wired to an actor whose UWorld
  isn't valid

### Removed

- **Anonymous-namespace `ScanActorForStaleTags`** in
  `SimpleQuestEditorUtils.cpp` — replaced by the public version above
- **`SimpleQuest.Debug.ScanBlueprintCDOs` and
  `SimpleQuest.Debug.ScanUnloadedLevels` console commands** — original
  author's note explicitly slated these for removal once Phase 4's
  panel button was in place. Phase 4 + Phase 5 (commandlet) both
  shipped in 0.3.4; the console commands were strictly inferior to
  the panel + commandlet surfaces

### Known Limitations

- **BP CDO undo is a no-op.** Clear on a BP CDO row persists
  permanently across save (the underlying mutation propagates to
  the Blueprint's class state). Ctrl+Z does not visually restore
  the row, and the underlying tag stays cleared on the BP. Two
  approaches were tried during development and both failed —
  force-recompile in `PostUndo` (didn't fix the visibility issue
  and added several seconds of lag per touched BP) and shadow-of-
  cleared-entries (the predicate's component weak-ptr check failed
  post-undo, dropping sibling rows on unrelated actors). Root
  cause is the BP-side template / CDO propagation contract — needs
  a refactor that routes through `FProperty::PreEditChange` /
  `PostEditChange` flow rather than direct container mutation.
  Slated for a focused investigation post-0.4.0; not blocking.
  Designer-visible warnings landed alongside on the per-row tooltip,
  Clear Selected (N) header tooltip, and bulk-clear confirmation
  dialog so designers see the limitation BEFORE the click rather
  than discovering it after
- **Slow-task progress bar lacks per-step granularity.** Outer bar
  stays at 0% during the scan and advances to 100% on completion;
  UE's secondary asset-loading bar shows real-time progress during
  sync-loads. Cosmetic. Plumbing per-step progress through
  `ScanActorBlueprintCDOs` / `ScanUnloadedLevels` /
  `ScanWorldPartitionActors` requires threading a callback through
  the scan internals — minor lift but no immediate user-pain driver

---

## [0.3.4] — 2026-04-25 — Stale Quest Tags Tier 2 (Project-Wide Scanning)

Project-wide stale quest-tag scanning. The Stale Quest Tags panel and a
new headless commandlet now cover the full project surface — loaded
levels (Tier 1, unchanged), Actor Blueprint defaults, and unloaded
levels including World Partition. Designers click **Full Project Scan**
in the panel to surface stale references that a normal pass wouldn't
catch; ship pipelines and CI runs invoke the commandlet directly via a
Windows `.bat` helper or a `UnrealEditor-Cmd.exe -run=StaleQuestTagsScan`
line, get structured JSON output, and gate on exit code: `0` clean, `1`
stale references found, `2` infra failure (couldn't init, JSON write
failed, etc.). Designed as the pre-flight + post-flight validator for
tag-identity work — particularly the `SimpleQuest.*` root namespace
consolidation slated for 0.4.0 — but useful any time a project ships.

The new scan tiers are opt-in and source-aware. The panel keeps its
sub-second Tier 1 refresh as the default; clicking Full Project Scan
fans out to Blueprint CDOs and unloaded levels (with a comprehensive-
vs-class-filtered World Partition toggle) wrapped in a slow-task with
progress notifications. Each row carries a Source badge — *Loaded* /
*BP CDO* / *Unloaded* — and the navigation affordance morphs to match:
Find frames the actor in its viewport for loaded entries, **Open BP**
opens the Blueprint editor for CDO entries, **Open Level** loads the
containing umap for unloaded entries. Per-row Clear works on all three
sources; affected packages roll into a panel-header **Save All
Modified (N)** button so the designer can review and save in bulk.

### Added

#### Stale Quest Tags panel — Tier 2 surfaces
- **Full Project Scan** button alongside the existing Refresh control.
  Refresh stays at Tier 1 (loaded levels — sub-second); Full Project
  Scan fans out to Tiers 1+2+3 wrapped in `FScopedSlowTask` with
  progress notifications. The panel caches the last-used scope so
  `PostUndo` / `PostRedo` re-scan against the same view (stops Ctrl+Z
  from silently narrowing the scope back to Tier 1 and dropping any
  Tier 2 rows the designer pulled in)
- **Source-aware row morphing**: per-row icon + a Source column with
  *Loaded* / *BP CDO* / *Unloaded* badges. Find button morphs into
  **Open BP** for CDO entries (opens the Blueprint editor) and **Open
  Level** for unloaded entries (loads the containing umap)
- **Save All Modified (N)** button in the panel header. Per-row Clear
  marks the affected package dirty and surfaces it here as a
  `TSet<TWeakObjectPtr<UPackage>>`; one click saves all of them and
  drops them from the tracking set. Stale entries pointing at packages
  that have been re-loaded since the last scan are dropped cleanly via
  the weak pointer
- Comprehensive-vs-class-filtered **World Partition scan mode** toggle
  (default: comprehensive — loads every WP actor; class-filtered:
  loads only descriptors whose actor class is in the quest-component
  class set, much faster at the cost of missing per-instance component
  additions)

#### Stale Quest Tags scan commandlet
- `UStaleQuestTagsScanCommandlet` (`UCommandlet` subclass; `IsEditor=
  true`, `IsClient/IsServer=false`, `LogToConsole=true`,
  `ShowErrorCount=true`). Run via
  `UnrealEditor-Cmd.exe <project>.uproject -run=StaleQuestTagsScan`
- Args:
  - `-OutputJson=<path>` writes structured output. JSON shape:
    `{ totalCount, openCount, bpCDOCount, unloadedCount, entries: [{
    source, actor, component, field, tag, package }] }`
  - `-FastWP` runs WP iteration in class-filtered mode (skips actor
    descriptors whose class can't carry a quest component); default
    is comprehensive (loads every WP actor)
- **Exit codes** for CI gating:
  - `0` — no stale references found
  - `1` — one or more stale references found
  - `2` — commandlet itself failed (init error, JSON write failure,
    Asset Registry timeout, etc.)
- Asset Registry is primed at the top of `Main` via
  `FAssetRegistryModule::Get().SearchAllAssets(/*synchronous*/ true)`
  before any scan runs — without this the freshly-spawned commandlet
  editor reports zero AR entries and every scan finds nothing
- Per-source summary line on stdout
  (`StaleQuestTagsScan: summary — Open=N, BPCDOs=M, Unloaded=K,
  Total=T`) plus one Warning-verbosity log line per stale entry
  (`StaleQuestTagsScan: [<Source>] actor=X component=Y field=Z
  tag=Q.R.S package=/Game/Foo`) so log-only runs without
  `-OutputJson` are still actionable

#### Windows `.bat` helper
- `SimpleQuestDemo/Scripts/RunStaleQuestTagsScan.bat` — resolves
  `UE_PATH` (inline assignment in the script OR the env var), finds
  the project's `.uproject`, invokes `UnrealEditor-Cmd.exe` with
  `-unattended -nopause -stdout` and forwards any extra args to the
  commandlet (e.g. `RunStaleQuestTagsScan.bat
  -OutputJson=stale-tags.json -FastWP`). Forwards the commandlet's
  exit code to the caller for CI / make-script consumption

#### Backend scan surfaces
- `FSimpleQuestEditorUtilities::FStaleTagScanScope` — boolean flag
  struct (`bLoadedLevels` / `bActorBlueprintCDOs` / `bUnloadedLevels`
  + `bComprehensiveWPScan`). Default-constructed scope =
  `{bLoadedLevels=true}`, preserving Tier 1 caller behavior bit-for-
  bit
- `FSimpleQuestEditorUtilities::EStaleQuestTagSource` — `Loaded` /
  `ActorBlueprintCDO` / `UnloadedLevelInstance`. Carried on every
  `FStaleQuestTagEntry` so the panel and commandlet output can
  attribute each stale reference to its discovery surface
- `ScanActorForStaleTags` — single helper consolidating the per-
  component walk logic shared across all three scan surfaces.
  Replaces the duplicated walk that previously lived inline in the
  Tier 1 scan path
- `ScanActorBlueprintCDOs` — walks every `UBlueprint` asset via
  Asset Registry filter, hydrates each generated class's CDO, runs
  `ScanActorForStaleTags` against actor-derived CDOs only.
  Non-actor BPs short-circuit before generated-class load
- `ScanUnloadedLevels` — iterates every `UWorld` asset in the AR,
  builds a skip set from currently-loaded editor world packages
  (Tier 1's territory), sync-loads each remaining umap, and
  dispatches by world type:
  - Non-WP world: walks `PersistentLevel->Actors` directly
  - WP world: hands off to `ScanWorldPartitionActors`
- `ScanWorldPartitionActors` — uses
  `FWorldPartitionHelpers::ForEachActorWithLoading` (the cooker's
  per-actor load/unload iteration pattern) wrapped in
  `FScopedEditorWorld` for commandlet-mode lifecycle discipline.
  Optional class-filter set built lazily from
  `BuildQuestComponentClassSet` (FastWP mode); default is
  comprehensive (loads every WP actor)

### Changed

- Stale-tag scan summary log lines (per-tier and overall) bumped from
  `Verbose` to `Display` verbosity. The commandlet's stdout pipeline
  now produces actionable per-world descriptor counts and final
  per-source totals without needing a `-LogCmds="LogSimpleQuest
  Verbose"` override
- The `Stale Quest Tags` panel's status line summarizes both the
  current visible-row count AND the last scope used (so it's clear
  at a glance whether the panel reflects a Tier-1-only refresh or a
  Full Project Scan)

### Fixed

- **Commandlet-mode World Partition iteration crashed during the
  helper's per-batch GC.**
  `FWorldPartitionHelpers::DoCollectGarbage` calls `CollectGarbage(
  IsRunningCommandlet() ? RF_NoFlags : GARBAGE_COLLECTION_KEEPFLAGS,
  true)` — in commandlet mode it passes `RF_NoFlags` as `KeepFlags`,
  which means *only root-set objects survive the GC pass*.
  `RF_Standalone` doesn't protect, asset-package ownership doesn't
  protect. A manually sync-loaded `UWorld` therefore becomes
  unreachable mid-iteration; `UWorldPartition::BeginDestroy` then
  asserts because the WP we just initialized isn't in `Uninitialized`
  state, and the sibling `UWorldPartitionSubsystem` (a tickable world
  subsystem) ensures because it was destroyed while still
  initialized. The fix: route every sync-loaded world through
  `FScopedEditorWorld` (engine's RAII helper at
  `Editor/UnrealEd/Public/EditorWorldUtils.h`, used internally by
  the WP convert commandlet). Construction handles `AddToRoot`,
  `GWorld` + `EditorWorldContext` swap, `InitWorld`,
  `UpdateModelComponents`, `UpdateWorldComponents`,
  `UpdateLevelStreaming`. Destruction handles `GEditor->Cleanse`,
  `DestroyWorld` (which routes through `CleanupWorld` + per-
  subsystem `Deinitialize` + `WP::Uninitialize`), `RemoveFromRoot`,
  `GWorld` + `EditorWorldContext` restore. The dispatch branches on
  `bIsWorldInitialized` so resident-from-prior-run worlds and
  externally-owned worlds (which the helper would assert against)
  scan directly without the wrapper

---

## [0.3.3] — 2026-04-25 — Catch-Up Outcome Recovery + Two-Layer State Foundations

A targeted release that closes the catch-up outcome recovery gap left by
0.3.2's BindToQuestEvent work. Subscriptions and observers that bind to an
already-resolved quest now recover the actual `OutcomeTag` — not the
previous `EmptyTag` placeholder — by reading from a new
`UQuestResolutionSubsystem` rich-record store keyed by quest tag. This
release also formalizes a two-layer state-architecture pattern: WorldState
remains the fast boolean-fact layer ("did X happen?" in O(1)); per-plugin
subsystems hold typed rich-record state ("what are the details?" in O(1)).

Three follow-on `BindToQuestEvent` reliability fixes ship in the same
release because they're inseparable from the catch-up behavior contract:
catch-up deferral to the next tick (fixes Accessed-None on user-cached
proxy references), per-phase duplicate-broadcast guards (closes the
one-tick race window opened by the deferral), and `RegisterWithGameInstance`
on the factory (canonical lifetime anchor; removes fragile dependency on
caller-side BP variable references).

Also folds in a tactile graph-ergonomics improvement: pin-precise drag-create
alignment in the questline graph editor — the connecting pin's connector nub
now lands exactly under the cursor on drag-from-pin spawns, regardless of
node type, content size, or which pin connects.

### Added

#### Two-Layer State Architecture (MVP)
- `UQuestResolutionSubsystem` — new `UGameInstanceSubsystem` exposing a
  read-only public API for quest resolution post-mortems:
  `GetQuestResolution(QuestTag)`, `HasResolved(QuestTag)`,
  `GetResolutionCount(QuestTag)`. Writes are private and gated by
  `friend class UQuestManagerSubsystem` — consumers physically can't
  mutate the registry. Preserves the manager's black-box doctrine:
  the manager remains the sole owner of orchestration; rich-data
  queries route through specialized read-only subsystems
- `FQuestResolutionRecord` — `USTRUCT(BlueprintType)` with three
  `BlueprintReadOnly` fields: `OutcomeTag`, `ResolutionTime` (double,
  world time at resolution), `ResolutionCount` (per-session repeat
  counter — subsumes the prior `QuestCompletionCounts` map)
- `UQuestManagerSubsystem::SetQuestResolved` writes the WorldState
  boolean fact AND the registry record atomically — single choke point
  preserves the two-layer write invariant. Never touch one layer
  without the other
- Lifetime is GameInstance-scoped, mirroring `UWorldStateSubsystem` and
  `UQuestManagerSubsystem`. Records reset naturally on PIE transitions

#### Catch-Up Outcome Recovery
- `UQuestEventSubscription::RunCatchUp` queries the registry for the
  recovered `OutcomeTag` instead of broadcasting `FGameplayTag::EmptyTag`
  on the no-filter path. Listeners that bind to an already-resolved
  quest now receive the actual outcome on `OnCompleted`
- `UQuestObserverComponent::RegisterQuestObserver`'s `bWatchEnd` catch-up
  block replaces its dual-path WorldState probing (per-filter-tag
  probes when filter set / EmptyTag fallback when not) with a single
  registry lookup followed by post-hoc `OutcomeFilter` matching.
  Mirrors the live `WatchedQuestCompletedEvent` decision path; the
  EmptyTag fallback is gone

### Fixed

- **BindToQuestEvent: Accessed None on cached proxy from catch-up.**
  `UK2Node_AsyncAction`'s standard expansion calls `Activate()` before
  firing the user's `Then` exec output. Designers wiring the AsyncTask
  pin into a `Set` off the primary `Then` chain hadn't cached it yet
  at the moment Activate ran. If `Activate()` fired a lifecycle delegate
  synchronously inside `RunCatchUp` (quest already resolved), the
  designer's downstream chain (e.g. `Print → Cancel(<var>)`) read a
  null reference. Fixed by deferring `RunCatchUp` to next tick via
  `SetTimerForNextTick` with a weak-pointer-protected lambda — same
  pattern as engine async tasks like `UAsyncTaskDownloadImage`. The
  K2 node's standard expansion now reliably completes (Activate
  returns → ThenOut fires → user's Set node runs) before any catch-up
  delegate fires
- **BindToQuestEvent: duplicate broadcast in deferral window.** The
  one-tick deferral introduced a narrow window during which a live
  signal could fire and, on next tick, catch-up could observe the
  same WorldState fact and broadcast the same lifecycle phase a
  second time. Closed via per-phase `bSawLive*` flags on
  `UQuestEventSubscription` set inside each `Handle*` after the
  `bCancelled` early-out and checked in `RunCatchUp` before each
  phase's broadcast. Listeners now receive exactly one broadcast per
  state transition. Documented edge case: a parent-tag subscription
  with the parent's *own* `Completed` fact also set during a child's
  live completion will suppress catch-up for the parent (the listener
  already received an `OnCompleted` for the child and would inspect
  `QuestTag` to differentiate). Accepted tradeoff vs. double-broadcast
- **BindToQuestEvent: missing `RegisterWithGameInstance` on factory.**
  `USimpleQuestBlueprintLibrary::BindToQuestEvent` constructed the
  proxy with `NewObject<UQuestEventSubscription>()` but never called
  `RegisterWithGameInstance(WorldContextObject)` — the canonical
  `UBlueprintAsyncActionBase` lifetime anchor. Without it, the
  action's lifetime depended on whatever strong references happened
  to exist (BP member variable, exec stack mid-fire), `SetReadyToDestroy`
  was a no-op, and fire-and-forget patterns risked premature GC.
  Fix: factory now anchors via `RegisterWithGameInstance`. `GameInstance`
  owns the strong reference until `SetReadyToDestroy` (called by
  `Cancel`); PIE exit cleans up automatically when the GameInstance
  tears down

### Changed

- `UQuestManagerSubsystem::QuestCompletionCounts` removed —
  `UQuestResolutionSubsystem::GetResolutionCount` is the new
  authoritative count source. `GetQuestCompletionCount` on the manager
  delegates to the subsystem (back-compat for any internal callers;
  external code should switch to `GetResolutionCount` directly)

#### Pin-precise drag-create alignment in the questline graph editor
- Replaces the previous `GetPinAlignmentOffset` heuristic (a fixed
  per-node-type offset assuming a "title bar ~24 + half pin-row ~12"
  layout) with a deferred Slate-geometry correction. Drag-from-pin
  spawns now land the connecting pin's connector nub exactly at cursor
  regardless of node type (Step / Quest / LinkedQuestline /
  combinator / group / etc.) or content-driven height variance
- Two placement paths covered behind a single panel-side queue:
  - QWERX hotkey path (`SQuestlineGraphPanel::OnPreviewKeyDown`) —
    enqueues alignment immediately after the spawn + autowire pass
  - Right-click action-menu path —
    `SQuestlineGraphPanel::OnGraphAddedNodeNotify` hooks
    `UEdGraph::OnGraphChanged` Add events and queues a pin-lookup
    that runs at the next Tick, after `FEdGraphSchemaAction_NewNode::PerformAction`
    has set `NodePosX/Y` to the action's drop location and
    `AutowireNewNode` has made the connection
- Centers on the connector glyph specifically (5.5px inset from the
  outer pin-widget edge per `FAppStyle`'s 11×11 `Graph.Pin.Connected`
  brush), not the pin+label widget center — corrects an early-version
  half-label-width offset
- Action-menu drop anchor is read from `Node->NodePosX/Y` at Tick
  time, not from `FSlateApplication::Get().GetCursorPos()` —
  preserves the original wire-drop point even if the user moved the
  cursor across the action menu before clicking
- `UQuestlineNode_Knot` blacklisted from the alignment queue — the
  schema's `TryCreateConnection` self-loop logic spawns knots at
  specific arch coordinates that should not be overridden
- Key+click no-drag spawn path keeps the existing heuristic offset
  (no FromPin to align against)

---

## [0.3.2] — 2026-04-24 — Authoring Diagnostics + Runtime Hardening

A full authoring-diagnostics pass plus the runtime safety net that
surfaced the need for it. Started from a user-reported ensure in a
Blueprint overlap handler — a stale gameplay tag tripped UE's
`FGameplayTag::MatchesAny` container iteration and hung the editor for
~10 seconds via `FDebug::EnsureFailed`. The fix layered out into
sanitized component getters, defense-in-depth publish/subscribe guards,
and a shared `IsTagRegisteredInRuntime` helper. Surfacing and cleaning
up the stale references needed its own tools, so the release also ships
a project-wide prereq validator and a component-side stale-tag cleanup
panel.

Rounded out with four additional authoring + runtime conveniences:
a duplicate-Outcome-routing compile warning, comment block support on
the questline graphs, a blueprint async action for subscribing to
quest lifecycle events, and a `FEditorUndoClient` hook on the graph
editor that fixes undo for any third-party node type (discovered while
investigating comment-node undo specifically).

### Added

#### Prereq Tag Validator (new toolbar action)
- `Validate Tags` toolbar button on the Questline Graph Editor —
  scans every `UQuestlineGraph` in the project, emits tokenized
  diagnostics to a new `QuestValidator` MessageLog listing with
  clickable per-node navigation. Read-only; never modifies assets
- Four diagnostic categories:
  - **Error**: prereq leaf references a missing fact tag
  - **Error**: Rule Exit with no GroupTag set
  - **Error**: Rule Exit references a rule that no Rule Entry in the
    project provides (authoring cross-reference; catches both
    unregistered tags and stale-registered orphans)
  - **Warning**: unused Rule Entry — no Rule Exit references it;
    message points at the Stale Quest Tags panel as the sweep path
- Validation is independent of the compiler: flags cross-graph drift
  and authoring hygiene the per-graph compile can't see. Validates
  against the runtime tag manager rather than the Asset Registry's
  `CompiledQuestTags` cache — catches `.Completed` state facts and
  `QuestPrereqRule.*` group tags that don't serialize into the AR tag

#### Stale Quest Tags panel (new nomad tab)
- Window → Developer Tools → Debug → Stale Quest Tags — sibling to
  the World State Facts panel. Lists quest-component tag references
  whose target isn't registered in the runtime tag manager. Pull-
  based; never auto-runs
- Scans loaded editor worlds, walks every
  `UQuestGiverComponent` / `UQuestTriggerComponent` /
  `UQuestObserverComponent` across `GEditor->GetWorldContexts`. One row
  per stale tag reference
- Per-row surfaces: Find (magnifying-glass icon, selects + frames the
  actor in its level viewport) and Clear (removes the stale tag from
  the component, marks actor dirty)
- Filter bar with case-insensitive substring match + live highlighting
  across Actor / Component / Field / Stale Tag columns
- Per-column sortable (ascending/descending toggle via header arrows)
- Alternating zebra row backgrounds + vertical-centered text
- Tier 1 scope: loaded levels only. Tier 2 (unloaded + Actor Blueprint
  CDOs, commandlet-capable) logged as follow-up

#### Runtime Helpers
- `FQuestStateTagUtils::IsTagRegisteredInRuntime(Tag)` — true iff
  `Tag` is well-formed AND currently registered in
  `UGameplayTagsManager`. Foundation for every stale-tag check across
  the runtime and editor surfaces
- `FQuestStateTagUtils::FilterToRegisteredTags(Container, ContextLabel)`
  — returns a copy of `Container` with unregistered tags stripped, with
  Warning logs per stale tag naming the context. Used by the new BP-
  facing sanitized getters
- `UQuestComponentBase::RemoveTags(TagsToRemove)` — new virtual,
  parallels `ApplyTagRenames`. Concrete overrides on giver / target /
  observer remove matching tags from authored containers and mark the
  owning actor dirty. Powers the Stale Quest Tags panel's Clear action

#### BP-Safe Sanitized Getters
- `UQuestGiverComponent::GetRegisteredQuestTagsToGive()` — registration-
  filtered view of `QuestTagsToGive`. Safe to pass to tag-library
  `Filter` / `HasAny` / `MatchesAny` calls that assert on stale entries
- `UQuestTriggerComponent::GetRegisteredStepTagsToWatch()` — same pattern
  for `StepTagsToWatch`
- `UQuestObserverComponent::GetRegisteredWatchedStepTags()` and
  `GetRegisteredWatchedQuestKeys()` — for `WatchedStepTags` and the keys
  of the `WatchedTags` TMap
- Raw accessors on `UQuestObserverComponent` (`GetWatchedStepTags` /
  `GetWatchedTags`) — const-ref views of the authored containers, for
  the editor-side stale-tag scan

#### Duplicate-Outcome-Routing Compile Warning
- The compiler now emits a tokenized warning when a single content-node
  output pin reaches two or more distinct Outcome terminals that share
  an `OutcomeTag`. Authoring is ambiguous in that configuration — the
  compiler accepts the union of reached destinations, but one outcome
  should route through exactly one terminal. Navigation tokens on the
  source node and every duplicate terminal
- `FQuestlineGraphCompiler::ResolvePinToTags` threads an optional
  per-tag visited-exits collector through the forward walk (defaults to
  `nullptr`; existing call sites unchanged). The outcome-routing loop
  passes a collector, inspects it post-walk for duplicates, emits one
  warning per (OutcomeTag, set-of-Exits) group

#### Comment Blocks
- `UEdGraphNode_Comment` support on all questline graph tiers (top-level,
  Quest inner, LinkedQuestline view). Press `C` with nodes selected to
  wrap them in a comment box with standard 50px padding; press `C` with
  no selection to drop a blank comment at the cursor. Right-click the
  graph background → "Add Comment…" in the action palette as an
  alternative entry point
- `FGraphEditorCommands::CreateComment` mapped on the questline graph
  editor's `GraphEditorCommands` list; schema contributes the palette
  entry via `GetGraphContextActions` (suppressed when dragging from a
  pin since comments don't participate in wiring)

#### Bind To Quest Event (BP async action + C++ helpers)
- `UQuestEventSubscription` — new `UBlueprintAsyncActionBase` subclass
  with four output delegates: `OnActivated`, `OnStarted`, `OnCompleted`
  (carrying the `OutcomeTag`), `OnDeactivated`. Subscribes to all four
  lifecycle event channels on a single quest tag and stays bound until
  `Cancel()` is called or the `UGameInstance` tears down. Designed for
  hierarchical tag subscriptions — subscribing on a parent tag
  (e.g. `Quest.MyLine`) receives events for every descendant quest
- Catch-up on activation: any already-asserted quest-state fact fires
  the corresponding pin immediately, mirroring
  `UQuestObserverComponent::RegisterQuestObserver`
- BP factory `UQuestEventSubscription::BindToQuestEvent(WorldContext, QuestTag)`
  — DisplayName "Bind To Quest Event", `BlueprintInternalUseOnly` +
  `HidePin`/`DefaultToSelf` on `WorldContextObject` so the pin is
  auto-wired to Self in BP graphs
- C++ one-liner template on the BP library for direct handle-based
  subscriptions: `USimpleQuestBlueprintLibrary::SubscribeToQuestEvent<TEvent>`
  resolves the signal subsystem, guards the tag against
  `IsTagRegisteredInRuntime`, and returns an `FDelegateHandle`.
  Companion `UnsubscribeFromQuestEvent(WorldContext, QuestTag, Handle)`
  for teardown

### Fixed

- Undo failure for `UEdGraphNode_Comment` placement — `FQuestlineGraphEditor`
  now inherits `FEditorUndoClient` and forces `NotifyGraphChanged` on
  the current graph from `PostUndo` / `PostRedo`. `UK2Node_AsyncAction`
  and other third-party node types whose `PostEditUndo` doesn't
  broadcast graph-change now get a reliable post-undo refresh. Covers
  every node type uniformly, not just comments

- Runtime ensure hang on stale-tag Blueprint iteration — UE's
  `FGameplayTag::MatchesAny` ensures when iterating a container
  holding an unregistered tag. Demo `BP_QuestGiverActor`'s overlap
  handler was passing the giver's raw `QuestTagsToGive` into
  `FGameplayTagContainer::Filter`, producing a ~10 second `EnsureFailed`
  hang (stack walk + crash report). Fixed via the sanitized getters
  above + BP node swap on the demo actor. No more ensure; stale tags
  skipped silently with a Warning log pointing at the Stale Quest Tags
  panel
- `UQuestNodeBase::ResolveContextualTag` was calling `RequestGameplayTag`
  without `ErrorIfNotFound=false` — the one outlier across the whole
  plugin. Latent foot-gun that would ensure on any path passing an
  unregistered `TagName`. Now passes `false` explicitly with a Warning
  log + early return on invalid

### Changed

- `UQuestGiverComponent::GiveQuestByTag` and `RegisterQuestGiver` loop
  guards upgraded from `IsValid` to `IsTagRegisteredInRuntime` — stale
  tags skipped with a Warning log naming the stale tag and the actor
- `UQuestTriggerComponent::BeginPlay` subscribe loop — same upgrade
- `UQuestObserverComponent::RegisterQuestObserver` subscribe loop — same
  upgrade

#### Soft class references across authoring + runtime
- `UQuestlineNode_Step::ObjectiveClass`, `::RewardClass`, `::TargetClasses`
  flipped from `TSubclassOf` / `TSet<TSubclassOf<>>` to `TSoftClassPtr` /
  `TSet<TSoftClassPtr<>>`. The runtime counterparts
  (`UQuestStep::QuestObjective`, `UQuestNodeBase::Reward`) were already
  `TSoftClassPtr`; runtime `UQuestStep::TargetClasses`,
  `FQuestObjectiveActivationContext::TargetClasses`, and
  `UQuestObjective::TargetClasses` all flipped to match
- Questline asset packages no longer record hard dependencies on
  designer-authored Objective / Reward / target Actor BP classes.
  Measured impact: a populated test questline dropped from ~500 MB
  to ~54 KiB package footprint
- Soft→hard resolution happens at well-defined boundaries:
  `UQuestObjective::EnableQuestTargetClasses` and
  `UQuestManagerSubsystem::ActivateNodeByTag`'s Step branch call
  `LoadSynchronous` at step activation time; the already-loaded
  `UClass*` is cached in the runtime `ClassFilteredSteps` multimap so
  event-dispatch checks stay fast
- Slate widget display in `SGraphNode_QuestlineStep` uses
  `TSoftClassPtr::GetAssetName()` for class-name rendering without
  forcing the class asset to load
- Existing assets migrate on resave — `TSubclassOf` and `TSoftClassPtr`
  share the same `FSoftObjectPath` serialization shape, so UE
  transparently reinterprets older data. Resave each affected
  questline to drop the stale hard-dep records from its package

---

## [0.3.1] — 2026-04-23 — Objective Activation Lifecycle + Structured Payloads

Dominant feature: a restructuring of the objective activation surface.
Activation now delivers a typed `FQuestObjectiveActivationContext`
struct to objectives, with named fields + `FInstancedStruct CustomData`
extension — symmetric with the existing `FQuestObjectiveTriggerContext` on
the completion side. Four entry points feed the struct (authored step
defaults, external event bus, quest giver components, step-to-step
handoff), all merging additively. New `OriginTag` + `OriginChain` give
objectives first-class "who activated me" tagging and full activation-
history awareness across cascades, Quest containers, and
LinkedQuestline boundaries.

Also bundled: the graph editor polish pass — cross-graph giver display,
auto-compile for linked questlines, copy/paste/duplicate/cut command
wiring, Quest inner-graph deep-copy on paste, toolbar and picker
conveniences, plus a batch of rename- and compile-refresh fixes.

### Added

#### Activation Params Struct (dominant feature)
- `FQuestObjectiveActivationContext` — named activation-time fields
  (`TargetActors`, `TargetClasses`, `NumElementsRequired`,
  `ActivationSource`, `OriginTag`, `OriginChain`) plus
  `FInstancedStruct CustomData` for game-specific runtime extension.
  Symmetric with `FQuestObjectiveTriggerContext` on the completion side
- `UQuestObjective::OnObjectiveActivated` replaces `SetObjectiveTarget`
  — `BlueprintNativeEvent` taking the full params struct, accessed
  via `BlueprintProtected` + public `DispatchOnObjectiveActivated`
  wrapper. Subclasses override to read authored fields or typed
  `CustomData`

#### External Activation Entry Point 
- `FQuestActivationRequestEvent` published on
  `Tag_Channel_QuestActivationRequest` — programmatic activation
  entry for procedural generators, dialogue systems, save/load
  rehydration, test harnesses. Manager subscribes and routes without
  exposing a new public method on the subsystem (black-box preserved)

#### Giver-Authored Params 
- `UQuestGiverComponent::ActivationParams` — designer-authored
  `FQuestObjectiveActivationContext` carried with every give. Placed
  world singletons (shrines, dungeon-entrance actors) author their
  specific `TargetActors`, counts, `CustomData`, `OriginTag` directly
  in the Details panel
- `UQuestGiverComponent::GiveQuestByTag(QuestTag, Params)` promoted
  signature — optional runtime `Params` arg (`AutoCreateRefTerm`
  makes the BP pin truly optional). Merges additively with the
  component's authored `ActivationParams` using the same rules as
  the step-side merge
- `ActivationSource` defaults to `GetOwner()` when neither authored
  nor caller sets it; designer-authored `OriginTag` seeds the
  initial `OriginChain`

#### Step-to-Step Forward Params 
- `UQuestObjective::CompleteObjectiveWithOutcome` gains optional
  `InForwardParams` arg (`AutoCreateRefTerm`) — completing objective
  specifies an `FQuestObjectiveActivationContext` to carry forward
  into the next step's activation. Merges additively with the
  downstream step's authored defaults. Both `InCompletionContext` and
  `InForwardParams` are BP-optional via `AutoCreateRefTerm`
- `K2Node_CompleteObjectiveWithOutcome` — new `Forward Params`
  input pin with per-pin tooltip explaining the additive merge
  rules + common uses. `Completion Data` pin now also carries a
  full per-pin tooltip. Node-level tooltip rewritten to cover all
  three authored inputs

#### Chain Propagation
- `OriginTag` — immediate-origin tag stamped onto the activating
  node; designer escape hatch for "who activated me?" BP branching
- `OriginChain` — full activation history array, oldest-first.
  Extended at every hop: step-to-step via `ChainToNextNodes`, across
  `UQuest` boundaries via `ActivateNodeByTag`'s Quest branch,
  across `LinkedQuestline` boundaries automatically (LinkedQuestline
  inlines as a `UQuest` at compile time). Every hop contributes
  exactly one entry — no gaps, no duplicates across boundaries

#### Graph Editor Polish
- Copy / paste / duplicate / cut command wiring on the questline
  graph editor (`FGenericCommands::Copy` / `Paste` / `Duplicate` /
  `Cut` + handlers modeled on `FBlueprintEditor`, clipboard via
  `FPlatformApplicationMisc` with `ApplicationCore` module dep)
- Quest inner-graph deep-copy on paste — pasted Quest nodes carry
  a full deep copy of their inner graph, labels + topology + pin
  connections intact, with fresh compiler-level identities
  (`RegenerateInnerGraphIdentitiesRecursive` + `PostPasteNode`)
- Graph Defaults toolbar button — jumps to the graph's root
  properties (FriendlyName, metadata) without hunting in the
  Details panel
- Outcome node inline tag picker — outcome tag pickable directly
  on the Outcome node widget rather than via the Details panel
- Auto-compile linked questlines — compiling a graph automatically
  recompiles any graphs that link into it, keeping cross-graph
  state consistent without manual compile cycles
- Cross-graph contextual giver display on all content nodes —
  Quest / LinkedQuestline / Step nodes show their associated giver
  actors with context-aware resolution across linked graph
  boundaries; `bGiversExpanded` lifted to component base
- `FriendlyName` `FText` on `UQuestlineGraph` — preferred over
  asset name in titles, tooltips, and outliner root display
- LinkedQuestline title format + inline asset picker (title lock
  when an asset is picked)

### Changed

#### Struct Promotions
- `PendingActivationParams` promoted from `UQuestStep` to
  `UQuestNodeBase` so any node type can be pre-stamped by cascade
  routing — unblocks `UQuest` / LinkedQuestline boundary chain
  preservation

#### Authoring
- Details-panel rename propagation — editing a node's name from
  the Details panel triggers the same propagation + compile-
  invalidation flow as in-graph rename
- Container rename propagation — renaming a Quest container
  updates all inner-graph-contained node tags and downstream
  references
- Stale-warning banner generalization in the Details panel —
  previously hardcoded to a single case; now covers all content-
  node kinds uniformly

### Removed
- `UQuestStep::TargetVector` + `UQuestlineNode_Step::TargetVector`
  — positional data now routes through `CustomData` (vectors have
  no sensible additive merge semantic)

### Fixed
- Compile-status icon regression after auto-compile-linked landed
  — neighbor-broadcast refreshes were resetting status to Unknown;
  fixed with `bSuppressDirtyOnGraphChange` guard across
  `RefreshAllNodeWidgets`
- Cross-asset compile refresh — when a linked questline recompiles,
  parent assets that reference it now refresh their compile status
  without a manual re-open
- Refresh recursion — graph-change notification loops through
  nested Quest inner graphs without duplicate work
- Objective BP visibility lockdown — internal objective lifecycle
  methods (`TryCompleteObjective`, `ReportProgress` et al.)
  properly `BlueprintProtected` + public C++ dispatcher wrappers;
  no longer leak into arbitrary BP call menus
- Linked-questline runtime participation — previously a
  LinkedQuestline node could fail to wire into the runtime graph
  depending on load order; fixed by normalizing the compile-time
  inline handoff
- Prerequisite expression compilation dropped leaves on multi-input
  AND / OR when the AnyOutcome branch fired — a chained
  `OutExpression.Nodes[Idx].ChildIndices.Add(OutExpression.Nodes.Add(...))`
  held a dangling reference when the `TArray` reallocated mid-loop,
  silently losing every child after the first. Symptoms: AND(Left, Right)
  prereqs that only checked Left; unreleasable steps in deep graphs.
  Fix sequences the `Nodes.Add` before the back-index
- Utility node (ActivationGroup Entry/Exit, GroupSetter/Getter,
  PrereqRule monitor) output-pin wiring resolved with the wrong
  `TagPrefix` when compile recursion unwound — Pass 2b iterated the
  shared `UtilityNodeKeyMap` unconditionally and rewrote nested
  utility nodes' `NextNodesOnForward` using each outer graph's prefix.
  Symptoms: group-entry cascades targeting shallow tags like
  `Quest.NewTest.Left_Two` when destinations lived at
  `Quest.NewTest.Secret_Level.Near.Left_Two`. Pass 2b now iterates
  only utility nodes belonging to the current graph
- `UQuestManagerSubsystem` subclass arbitration — every concrete
  subclass was being instantiated by UE's default
  `ShouldCreateSubsystem`, not just the one designated in project
  settings. Designated quest manager class now gates creation
  (`ShouldCreateSubsystem` override checks `USimpleQuestSettings`);
  other subclasses are silently suppressed so signal-bus handlers
  don't double-fire
- Prerequisite Rule monitors latched permanently on first
  satisfaction, breaking any expression with a `NOT` — the rule
  would publish immediately at activation time if the negated leaf
  wasn't yet asserted, then unsubscribe and never re-evaluate when
  the leaf actually fired. Rule monitors are now dynamic: they
  stay subscribed for the rule's lifetime and mirror the
  expression's current truth value, adding or retracting the
  group fact as leaves transition
- Cross-PIE-session state leak on compiled node instances — the
  instances live on the `UQuestlineGraph` asset and survive PIE
  transitions, but their subscription handles, deferred-prereq
  state, giver-gated flags, and Piece D scratch slots were from
  the prior session's dead subsystems. Session 2 would skip
  re-subscription (handles map already populated), silently
  disconnecting rule monitors from the live signal bus. New
  `UQuestNodeBase::ResetTransientState` virtual wipes this state;
  called per compiled node by `ActivateQuestlineGraph` before any
  other wiring
- Linked-asset PIE debug visualization was blind to cross-graph
  context — halos and the Prerequisite Examiner both queried
  `WorldState` with the standalone-compile tag (e.g.
  `Quest.SideQuestQL.Near.Left`) while live facts were nested
  under the active parent (`Quest.NewTest.Secret_Level.Near.Left`).
  Viewing a linked questline asset during PIE showed no feedback
  on any inner node. `FQuestPIEDebugChannel::ResolveRuntimeTag`
  and `QueryLeafState` now fall back to contextual tags via a new
  `CollectContextualNodeTagsForEditorNode` Asset Registry walk
  (extracted from the existing contextual-giver/observer machinery)
- Diagnostic-log volume under `LogSimpleQuest VeryVerbose` —
  `FindCompiledTagForNode` was printing a per-slot iteration dump
  on every call from editor paints, reaching ~260 lines per tick.
  `IsContentNodeTagCurrent` and `ReconstructNodeTag` similarly
  logged per-invocation on the hot path. All three are now silent
  on the success path; misses retain their Warning/Verbose logs

---

## [0.3.0] — 2026-04-26 — Compiler, Portal Vocabulary, Inspection Surfaces, PIE Debug Overlay

A major design iteration centered on the visual graph editor. The graph
now compiles into runtime quest data. Designers author nested
prerequisite expressions, named outcomes, reusable prerequisite rules,
and hierarchical activation groups — all visually. Four inspection
surfaces expose runtime state directly in the editor during PIE.
SimpleCore graduates to a multi-module plugin with its own editor-side
inspector.

### Added

#### Compiler + Runtime Bridge
- `FQuestlineGraphCompiler` translates authored graphs into runtime
  nodes and compiled Gameplay Tags, registered as native via
  `FNativeGameplayTag`
- Compile toolbar action (single graph) + Compile All menu command
- Compiled tags persisted to `Config/SimpleQuest/CompiledTags.ini` for
  startup availability before the Asset Registry finishes loading
- Asset Registry scan registers tags from all questline assets at game
  start
- `FMessageLog("QuestCompiler")` replaces `UE_LOG` for compiler
  diagnostics — clickable toasts open a dedicated log page on failure
- Cross-graph parallel-path compile-time warning

#### Graph Authoring
- Named outcomes replace binary Success / Failure — designers author
  any number of named outcome tags per quest/objective and wire each
  to its own downstream path
- Prerequisite expression system with full AND / OR / NOT combinators
  supporting arbitrary nesting
- Reusable Prerequisite Rules — Entry/Exit portal pair letting a named
  rule be evaluated from multiple sites without duplication
- Activation Groups — Entry/Exit portal pair providing many-to-many
  node activation topology without per-wire bookkeeping
- Utility nodes: `SetBlocked` / `ClearBlocked` with tag-container
  picker for designer-authored quest gating
- Step-level nodes — quests composed of ordered Step nodes carrying
  inline objective class pickers
- `LinkedQuestline` node embedding a referenced questline asset, with
  outcome pins synced from the linked asset
- Custom Slate widgets for combinator, group, utility, and step nodes
  — compact layouts, inline tag pickers, dynamic pin UI, "Add pin"
  controls where applicable
- Double-click on a content / portal node navigates to that node in
  the graph editor (cross-graph navigation supported)
- Tagged content handles: every content node carries a stable
  `QuestGuid` surviving rename; outliner + examiner panels use
  GUID-based references so navigation survives rename operations

#### Inspection Surfaces
- **Questline Outliner** — nomad panel tab listing every content and
  portal node in the open questline with double-click navigation
- **Entry Source panel** — Details customization on Entry nodes
  showing every effective source reaching the Entry via a cross-graph
  walk
- **Group Examiner** — panel listing Activation and Prerequisite
  groups with member counts, expansion, navigation to source nodes
- **Prereq Expression Examiner** — nested algebraic box layout of the
  pinned prerequisite expression; per-operator color inheritance
  (AND green, OR cyan, NOT red, RuleRef amber); collapsible
  combinators and RuleRefs; cross-editor hover halos that highlight
  the corresponding graph nodes
- **PIE Graph Debug Overlay (Tier 1)** — per-state colored halos on
  content-node widgets in the graph editor while PIE is active,
  driven by the new `FQuestPIEDebugChannel` reading `QuestState.*`
  facts from the PIE world's `UWorldStateSubsystem`
- **Prereq Examiner PIE coloring (Tier 2)** — live leaf satisfaction
  tints with AND / OR / NOT roll-up on every layer of the expression
  tree; hover emphasis model decouples fill (follows cursor) from
  border (emphasizes inputs)
- **WorldState Facts panel** — new `SimpleCoreEditor` module; nomad
  tab listing all asserted `WorldState` facts during PIE with
  case-insensitive substring filter, alphabetical sort, live per-tick
  refresh

#### Quest Event Context Model
- `FQuestObjectiveTriggerContext` struct carrying `TriggeredActor`,
  `Instigator`, counter state, and `FInstancedStruct CustomData` for
  game-specific extension
- `FQuestNodeInfo` struct carrying compiled display metadata
  (`QuestTag`, `DisplayName` `FText`) baked by the compiler
- `FQuestEventPayload` wrapping `FQuestNodeInfo` + optional
  `FQuestObjectiveTriggerContext` for outbound events
- All outbound events (Started, Ended, Enabled, Deactivated,
  Progress) carry `FQuestEventPayload`
- `UQuestTriggerComponent::Send*` methods accept optional `CustomData`
  via `AutoCreateRefTerm` (BP pin optional, C++ default-constructs)
- `FQuestObjectiveTriggered` / `Killed` / `Interacted` gain
  `CustomData` fields plumbed through to subsystem handlers

#### Runtime
- `UCountingQuestObjective` subclass — counter state
  (`CurrentElements` / `MaxElements`, `SetCurrentElements`,
  `AddProgress`) extracted from base `UQuestObjective`; non-counting
  objectives inherit cleanly from the minimal base
- `FQuestProgressEvent` fires per trigger (not just on completion) for
  UI reactivity (e.g. kill-counter updates from 3/5 to 4/5)
- Quest state facts in the `QuestState.<Tag>.*` namespace:
  `.Live`, `.Completed`, `.PendingGiver`, `.Deactivated`, `.Blocked`
- Autowire: rule-aware priority walker with Deactivation pin
  auto-expansion (dragging from a `Deactivated` output auto-expands
  the target node's deactivation pins before routing the wire)

#### SimpleCore
- `UWorldStateSubsystem::GetAllFacts()` — read-only const-ref
  accessor for inspection surfaces (not a UFUNCTION; mutation still
  exclusively through `AddFact` / `RemoveFact` / `ClearFact`)
- `SubscribeRawMessage<T>` / `PublishRawMessage` — `FInstancedStruct`
  delivery without type-slicing, supporting generic forwarding
  (e.g. SimpleCore ↔ GameplayMessageRouter bridges)
- New module: **`SimpleCoreEditor`** — editor-side PIE debug channel
  (`FSimpleCorePIEDebugChannel`) and `WorldStateFacts` nomad tab,
  usable by any SimpleCore consumer regardless of whether SimpleQuest
  is present

#### Plugin Presentation
- `SimpleQuestStyle` Slate style set with SVG class icons (64px, 16px)
- Plugin icon applied to the asset type thumbnail, K2 Complete
  Objective node, and Questline Outliner tab

#### K2 Nodes
- `K2Node_CompleteObjectiveWithOutcome` — custom K2 node with
  outcome tag pin, typed Context pin, and integrated Slate widget

### Changed

#### Vocabulary + Renames
- Terminal nodes: **Entry → Start**, **Exit → Outcome** (user-facing)
- Portal nodes: **Group Setter / Getter → Entry / Exit** (activation
  and prerequisite both use the portal metaphor)
- WorldState namespace: `Quest.State.*` → `QuestState.*`
  (`QuestStateTagUtils::Namespace` as the single source of truth)
- Runtime class renames to match portal vocabulary:
  `GroupSignalSetterNode` → `ActivationGroupSetterNode`,
  `GroupSignalGetterNode` → `ActivationGroupGetterNode`

#### Graph Schema
- Unified signal-identity model: every wire carries a Signal; Signal
  identity is `(source node, outcome)` with `AnyOutcome` absorbing
  specifics on the same node
- `CanCreateConnection` / `TryCreateConnection` collapsed onto a
  shared comparator (`PinsRepresentSameSignal`, `SignalSetsCollide`)
- Duplicate-source dedupe and parallel-path detection unified across
  previously separate code paths
- Self-loop rules tightened: only `QuestOutcome` and
  `QuestActivation` outputs may loop back to the same node's
  `Activate`; all other self-connections blocked
- `UQuestlineNodeBase::AutowireNewNode` replaces the schema-level
  hook — per-node priority walker with role-based pin categorization

#### Event Payloads
- `FSignalEventBase` dissolved — all events are plain USTRUCTs with
  no base-class requirement
- Routing tag is an explicit `PublishMessage` parameter (no longer
  embedded in payload)
- `SignalSubsystem` walks tag hierarchy on publish — a subscriber on
  `Quest.Questline1` receives events from every quest within

#### Class Hierarchy
- `UQuestNodeBase` (runtime) and `UQuestlineNodeBase` (editor)
  restructured as base classes; content nodes descend from
  `UQuestlineNode_ContentBase`
- `UQuestlineGraph` gains `FriendlyName` `FText` — preferred over
  asset name in titles, tooltips, outliner root display
- `UQuestlineNodeBase::PostEditUndo` broadcasts `NotifyGraphChanged`
  so dynamic-pin widgets rebuild after undo operations

#### Extensibility
- `ISimpleQuestEditorModule` formalized with registration-based
  extensibility tiers:
  - Tier 1: self-describing types (subclass + override classification
    virtuals)
  - Tier 2: replaceable policies (`FQuestlineGraphTraversalPolicy`)
  - Tier 3: factory-registered algorithms (`FQuestlineGraphCompiler`)

### Removed

#### Legacy Events
- `FQuestPrerequisiteCheckFailed`
- `FQuestRegistrationEvent`
- `FQuestRewardEvent` (reward data now carried as a field on
  completion events)
- `FQuestStepCompletedEvent`, `FQuestStepPrereqCheckFailed`,
  `FQuestStepStartedEvent`
- `FQuestTryStartEvent`
- `FQuestlineEndedEvent` (vestige of old two-level model)
- `FSignalEventBase` base class

#### Legacy Nodes
- `UQuestlineNode_Exit_Success` / `UQuestlineNode_Exit_Failure` —
  replaced by a single `UQuestlineNode_Exit` (Outcome) with a
  designer-picked `OutcomeTag` (any outcome; Success / Failure are
  just conventional names)

#### Dead Code
- `PossibleOutcomes` UPROPERTY (discovery via K2 + UPROPERTY
  reflection supersedes)
- `UQuestSignalSubsystem` — renamed to `USignalSubsystem` and
  extracted into SimpleCore
- `SignalTypes.h`, `SignalUtilities.h`
- Legacy `Config/Tags/SimpleQuestCompiledTags.ini` location —
  relocated to `Config/SimpleQuest/CompiledTags.ini` with automatic
  migration delete on editor startup

### Fixed
- Undo / redo crash on dynamic-pin operations (Import Outcome Pins
  and other pin-rebuild flows) — `PostEditUndo` now broadcasts
  `NotifyGraphChanged` so Slate pin widgets reconstruct against the
  restored `Pins` array
- Self-loop connection validation rejected legitimate loops and
  accepted some illegal combinations (e.g. `Deactivated → Activate`);
  guard moved before the deactivation block
- Auto-knot insertion fired for illegal connections
  (same root cause)
- Stale tag cleanup on recompile — registry key mismatch between
  startup path (`GetObjectPathString`) and compile path
  (`GetPackage()->GetName()`) left two entries per graph, old one
  never replaced. Normalized to `PackageName` across the board
- Group setter forward-reach dedupe — colliding signals reached a
  setter via getter + direct path; new `CheckGroupSetterForwardReach`
  catches the retroactive hole
- Hover halo off-screen paint — graph-space viewport culling added
  to all halo passes in `SQuestlineGraphPanel::OnPaint`
- Group Examiner pin-role drift after portal rename — stale FName
  literals ("Activate" / "Forward") replaced with `EQuestPinRole`
  role-based lookup
- PIE debug channel subsystem resolution for Simulate In Editor —
  primary path now uses `GEditor->PlayWorld` (works for both PIE
  and SIE); world-context iteration retained as fallback
- Compile toolbar button visually present but silently did nothing
  — `CompileQuestlineGraph` command was never mapped to an action;
  `MapAction` added in `BindGraphCommands`

---

## [0.2.0] — 2026-03-28 — Visual Graph Editor: Schema & Connections

### Added
- Full connection validation in `UQuestlineGraphSchema::CanCreateConnection`:
    - Prevents duplicate signal paths from the same source quest node
    - Prevents parallel paths to the same destination through reroute nodes
    - Enforces exit node rules: a quest node may not route multiple outputs
      to the same exit node, directly or through reroutes
    - Enforces that a single output pin leads to at most one exit node
- Custom wire rendering via `FQuestlineConnectionDrawingPolicy`:
    - Green wires for Quest Success paths
    - Red wires for Quest Failure paths
    - White wires for Any Outcome and Activation paths
    - Dashed wire rendering for Prerequisites connections
    - Spline hover detection for all wire types
- Double-clicking a wire now inserts a Reroute node in-place
- Hotkey node placement matching standard Blueprint conventions:
    - `Q + click` — place Quest node
    - `S + click` — place Quest Success exit node
    - `F + click` — place Quest Failure exit node
    - `R + click` — place Reroute node
    - Pressing a valid key while dragging a wire places and connects
      the corresponding node immediately at the cursor
        - Node placement by hotkey aligns the cursor with the node's
          relevant input pin, matching standard Blueprint behavior
- `SQuestlineGraphPanel` wrapper widget providing graph-aware input
  handling with correct Slate focus lifecycle management

---

## [0.1.0] — 2026-03-25 — Visual Graph Editor: Scaffolding

### Added
- `UQuestlineGraphSchema` — custom graph schema for the questline editor
- Editor node types:
    - `UQuestlineNode_Entry` — questline start node (non-deletable)
    - `UQuestlineNode_Quest` — represents a single quest; pins: Activate,
      Prerequisites (input), Success, Failure, Any Outcome (output)
    - `UQuestlineNode_Exit_Success` / `UQuestlineNode_Exit_Failure` — terminal
      outcome nodes
    - `UQuestlineNode_Knot` — reroute/passthrough node with dynamic
      type propagation matching the first connected wire
- `FQuestlineGraphEditor` — asset editor toolkit hosting the graph viewport
- `UQuestlineGraph` — editor graph asset containing the `UEdGraph`
- Basic node auto-wiring (`AutowireNewNode`) on all node types:
    - Output pin drags connect to Activate by default on Quest nodes
    - Input pin drags connect from Any Outcome by default on Quest nodes
    - Exit nodes only accept connections from output pins

---

## [0.0.1] — 2025-10-22 — Event Bus

### Added
- Runtime event bus supporting decoupled quest state communication

---

## [0.0.0] — 2025-05-30 — Initial Prototype (GameDev.tv Game Jam — USS Proteus)

### Added
- Core DAG data structure for representing questline graphs at runtime
- Quest node data model with Success, Failure, and Any Outcome resolution
- Initial proof-of-concept during game jam development

# SimpleQuest
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE) ![Unreal Engine](https://img.shields.io/badge/Unreal-5.6%20%7C%205.7%20%7C%205.8-dea309?style=flat&logo=unrealengine)

**A game progression framework for Unreal Engine.** Free and MIT licensed.

SimpleQuest is for progression, the part of a game that decides what happens next: which quest opens when another ends, which door unlocks once three things are true, which ending a choice leads to. You author that flow in a graph that will look familiar if you've used Blueprints, and your game's own systems - combat, dialogue, inventory, anything that fires an event - move it forward without ever referencing it.

![A gif showing a demo of wiring up a questline graph](https://github.com/user-attachments/assets/2d781670-1dc5-454f-bd50-1897194c7b58)

---

## Why it exists

SimpleQuest began as a single question: *how do you make one quest genuinely non-linear?* Despite the name, the pieces that answered that question - outcomes that branch, conditions that compose, and events at every stage of a quest's life - turned out not to be about quests at all. The same pieces build story missions, tutorials that adapt to the player, achievements, reputation and relationship systems, unlock trees, and multi-step puzzles.

Progression is really two things: a large body of data, and the flow that connects it. A table is a convenient way to organize large amounts of data, but it's a terrible way to visualize and author complex connections between elements. Graphs offer a clearer visual expression of a branching and converging flow, but Unreal's built-in tools aren't well suited to the task. Progression logic has a different shape from Blueprints' linear execution and strongly typed outputs. It is a web rather than a tree, where a single outcome can start one step, unlock another, and close a third depending on how the downstream steps are connected. Its gates are standing conditions rather than branches evaluated once. And it unfolds over hours of play, potentially spanning level loads and saves, rather than within a single execution.

Unreal already has an answer for domains like this: dialects of its visual scripting, each a custom asset editor shaped for one region of game development. The Material Editor is the dialect for shaders, Niagara for particles, and Behavior Trees for AI decisions. Progression has no dialect of its own.

SimpleQuest seeks to address that gap using what Unreal already ships - gameplay tags, subsystems, and Slate UI - to create a custom editor that extends the visual language of Blueprints.

A questline can also be authored from plain-text tables or exported to them, edited, and imported back. Those tables merge like code, open in a spreadsheet for bulk editing, and can be reviewed in pull requests - all considerably harder to do with binary `.uasset` files.

---

## What you get

- **Branches, not pass or fail.** A step finishes with an outcome you name - `Victory`, `Retreat`, `Negotiated` - and each one routes somewhere different, so a non-linear quest is built from the same pieces as a linear one.
- **Your systems stay yours.** Combat doesn't know it is finishing a quest step, and the step doesn't know what fired the event. The class you write to connect them, an Objective, can listen to anything in your game that fires an event.
- **Conditions as data.** Prerequisites combine via AND, OR, and NOT nodes to any depth; a condition you name once is reused by everything that needs it; and a waiting quest wakes the moment its conditions come true. Nothing polls.
- **Built for a game that ships.** An actor that streams in, spawns late, or comes back from a save receives the state it missed as soon as it registers. Saving is one snapshot you embed in the save game you already have.
- **Your game sets the pace.** Hold the flow after a step completes while an outro line or a reward popup plays, then release it. Rewards compose from sets and modifiers, so a transform written once applies to XP, currency, and loot alike.
- **You can watch it run.** During play the graph shows each node's state, a Facts Panel lists every fact the game holds, and validators scan the whole project - unloaded levels included - for references that no longer point anywhere.
- **Safe re-import.** Edit the exported tables - say, rebalance every reward amount in a spreadsheet - and re-import them into the questline you already have. Each row updates the node it was exported from, and a cell left blank keeps the node's current value. Before anything is written, a plan lists every change with its before and after values, and one undo reverses the whole operation.
- **Open where it matters.** Objectives, rewards, reward modifiers, and the quest manager itself subclass in Blueprint or C++. SimpleCore, the coordination layer underneath, works in any project on its own.

The [feature tour](Docs/Features.md) takes each of these deeper.

---

## How it works

Three ideas are central to the framework, the same three the QuickStart walkthrough emphasizes:

- **Objectives** describe what the player needs to accomplish. An Objective listens for events from your game and decides when it is done, and which outcome it finished with. This is the primary variation point of the framework, designed to be subclassed in either C++ or Blueprints.
- **Steps** place objectives in a progression. A questline graph wires Steps together, and each outcome a Step can finish with is a pin you wire to whatever comes next.
- **Prerequisites** describe the conditions under which progression becomes available. They gate a Step on what has already happened - another Step's outcome, or a fact set by any other system in your game - without forcing those things into a fixed order.

```
   Your game   (combat, dialogue, inventory - anything that fires an event)
       |
       |   events and facts
       v
   SimpleCore   (event bus + fact store)
       |
       v
   Objective   finishes with a named outcome
       |
       v
   Questline graph   routes the outcome to next Steps, rewards, and new facts
       |
       v
   Prerequisites   hold each next Step until what it waits on has happened
```

Everything in a graph is arranged around one node type. A Step is the only thing in SimpleQuest that completes; the rest of the graph decides when a Step may start and where each of its outcomes leads.

![A gif demonstrating a single Step node that expands to show additional configuration details](https://github.com/user-attachments/assets/9cc8e4f9-ee60-46fc-881a-5c45e38ff9d4)

Under the graph sits SimpleCore, a separate plugin with no knowledge of quests: an event bus routed by gameplay tag, and a store of facts anything can set and anything can read. SimpleQuest is built on it, and any other system in your project can use it directly.

[Architecture](Docs/Architecture.md) goes a level deeper: how a graph compiles, where state lives, and why late arrivals and save games need no special handling.

---

## Get started

You need Unreal Engine 5.6, 5.7, or 5.8, Visual Studio 2022 or Xcode with C++20 support, and [Git LFS](https://git-lfs.com/).

> **Don't use GitHub's "Code > Download ZIP" button.** The assets are stored with Git LFS, and that archive holds small placeholder files in their place. Clone the repository with Git LFS installed, or download a zip from [Releases](https://github.com/TheGeebus/SimpleQuest/releases).

1. Clone the repository, or download and extract a release.
2. Right-click `SimpleQuestDemo.uproject`, select **Generate Visual Studio project files**, and build the **Development Editor** target.
3. Open the project and press **Play**. The QuickStart map loads with the editor; walk to the green button in front of you and press **E**.

[Installation](Docs/Installation.md) covers adding both plugins to a project of your own.

**New to SimpleQuest?** Play all eleven rooms first - each one narrates itself as you go. Then read [The QuickStart, Chapter by Chapter](Docs/QuickStart/README.md) to see what was underneath each room, and [Building your first progression](Docs/BuildingYourFirstProgression.md) when you're ready to make your own.

**Writing C++?** Start the same way, because everything you extend plugs into the graph the QuickStart teaches. Then go to [Objectives](Docs/Objectives.md), the one class you will subclass first, and [Extending SimpleQuest](Docs/Extending.md).

---

## Documentation

| Page                                                                    | What it covers                                                                                 |
|-------------------------------------------------------------------------|------------------------------------------------------------------------------------------------|
| [Installation](Docs/Installation.md)                                    | Requirements, cloning with Git LFS, and adding the plugins to your own project                 |
| [The QuickStart, Chapter by Chapter](Docs/QuickStart/README.md)         | The eleven tutorial rooms: what you saw, what is in each graph, and what happened underneath   |
| [Building your first progression](Docs/BuildingYourFirstProgression.md) | The seven steps every QuickStart chapter was built with                                        |
| [Objectives](Docs/Objectives.md)                                        | The class you subclass to connect your game to the framework, and the lifecycle it can rely on |
| [Reacting to quest events](Docs/ReactingToQuestEvents.md)               | Listening to quest state from Blueprint, from C++, and through components                      |
| [Diagram: Lifecycle of a Step](Docs/StepLifecycleDiagram.md)            | A diagram illustrating the flow of events throughout the lifecycle of a single Step            |
| [Data Resolver](Docs/DataResolver.md)                                   | Progression data as text tables: export, edit, re-import, and gate it in CI                    |
| [Diagram: Pipeline of the Data Resolver](Docs/DataResolverDiagram.md)   | A diagram of each stage between a Questline graph and its files, and what plugs in where       |
| [Feature tour](Docs/Features.md)                                        | Every major feature, one paragraph each                                                        |
| [Architecture](Docs/Architecture.md)                                    | The compiler, the runtime, and SimpleCore underneath                                           |
| [SimpleCore](Plugins/SimpleCore/README.md)                              | The event bus and fact store underneath, for using them directly                               |
| [Extending SimpleQuest](Docs/Extending.md)                              | What to subclass or register when configuration isn't enough                                   |
| [Configuration](Docs/Configuration.md)                                  | Settings pages, log channels, and the tag files the plugin maintains                           |
| [Roadmap](Docs/Roadmap.md)                                              | What has shipped, what is planned, and what is reserved for the Pro module                     |
| [CHANGELOG](CHANGELOG.md)                                               | Every release, what changed in it, and what to check when you upgrade                          |

---

## Status

SimpleQuest is pre-1.0. The public API isn't frozen until 1.0, so a minor version can still carry a breaking change, and the [CHANGELOG](CHANGELOG.md) documents each one. The [roadmap](Docs/Roadmap.md) shows what's ahead, including the multiplayer replication and GAS integration planned for a paid Pro module after 1.0.

---

## Community and contributing

Questions, showcases, bug reports, and feature requests are all welcome on the [Simple Quest Discord](https://discord.gg/PN9kzPypeS) or as a GitHub issue. For a bug, include the engine version, a minimal reproduction, and any output from the `LogSimpleQuest` and `LogSimpleCore` log categories.

Code contributions are welcome and reviewed by the author. [CONTRIBUTING.md](CONTRIBUTING.md) covers what's in scope, what a pull request should carry, and how contributions are licensed.

---

## License

SimpleQuest is licensed under the standard [MIT License](LICENSE).

# SimpleCore
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE) ![Unreal Engine](https://img.shields.io/badge/Unreal-5.6%20%7C%205.7%20%7C%205.8-dea309?style=flat&logo=unrealengine)

**Let any part of your game say what happened, and ask what is true, without a reference to anything else.**

SimpleCore is an event bus and a fact store for Unreal Engine, both addressed by gameplay tags. Free and MIT licensed.

<!-- IMAGE: lead gif. The generator starts, the placed lamp lights, a second lamp spawns and is already lit. -->

---

## The problem it solves

A generator starts, and the lamps should come on. Each of Unreal's own tools needs one side to hold the other:

| Unreal gives you                 | What it asks for                                                              |
|----------------------------------|-------------------------------------------------------------------------------|
| Cast To, or a direct reference   | The generator has to know about every lamp                                    |
| An Event Dispatcher              | Each lamp has to get a reference to the generator before it can bind          |
| A boolean on the Game Instance   | Anything can read it, but nothing is told when it changes                     |

The first two also leave out a lamp that spawns or streams in a minute later. The event has already gone by.

SimpleCore puts two shared services between them, which any actor, component, or widget can reach:

- a **signal bus** for what just happened, and
- a **fact store** for what is true right now.

The generator adds the fact `Power.On`. Each lamp watches `Power.On`. Neither knows the other exists, and a lamp that arrives late is told the power is already on.

---

## Signal or fact?

This is the one choice you make each time you use it.

| In your game                    | Use        | Why                                                                                      |
|---------------------------------|------------|------------------------------------------------------------------------------------------|
| Lightning strikes               | **Signal** | It happens and it's over. Whatever is subscribed at that moment hears it                 |
| An item is picked up            | **Signal** | The same, with the item attached as data                                                 |
| The power is on                 | **Fact**   | It stays true. Anything can ask, and anything that arrives late is told                  |
| The boss has been defeated      | **Fact**   | Add it once and never remove it                                                          |
| The player is in combat         | **Fact**   | Facts are counted. Each enemy that joins adds one, and it's true until the last leaves   |

---

## What you get

- **Publish without references.** One Blueprint publishes a signal on a tag, with a struct of data attached if you want one. Anything subscribed to that tag hears it. Neither side holds the other.
- **Facts you can ask about.** Add a fact, check it, and remove it. Facts are counted, so two generators can both hold `Power.On`, and it stays true until the second one stops.
- **Late arrivals catch up.** An actor that spawns or streams in after the power came on is told so when it starts watching the fact. The message is marked as a catch-up, so the lamp can light without playing its switch-on sound.
- **A component for the common case.** Put **Simple Core Observer** on an actor, list the facts it cares about, and bind two events. It subscribes, catches up, and cleans up after itself.
- **See it while it runs.** The Facts Panel lists every fact and its count during Play In Editor.
- **Listen to a whole branch.** A subscription to `Weather` hears `Weather.Storm` and `Weather.Storm.Lightning` too, and is told which one was published. Any subscription can be narrowed to its exact tag.
- **One event on several tags, heard once.** A storm in the north can be both `Weather.Storm` and `Region.North.Weather`. Publish it on both in one call, and a handler listening to both is still called only once.
- **One object can listen for many things.** In C++, an object that keeps its rows as data subscribes once per row and binds the row's key. Each call says which row it is for.

SimpleCore is two subsystems, one component, a Blueprint library, and an editor module. It depends only on the engine, has no content, and adds no tags to your project.

---

## How it works

A signal goes to subscribers on the published tag and on every tag above it. It never goes down or sideways:

```
Publish on Weather.Storm.Lightning

Weather                          hears it
└─ Weather.Storm                 hears it
   ├─ Weather.Storm.Lightning    hears it
   └─ Weather.Storm.Rain         doesn't
```

A signal is gone once it's delivered. A fact stays: the store keeps a count for each tag, and the fact is true while its count is above zero. When a fact becomes true or stops being true, the store publishes that on the fact's own tag through the same bus.

Three names differ between these pages and the editor:

| These pages say | The editor and the code say                                |
|-----------------|------------------------------------------------------------|
| signal          | **message**, as in the **Publish Message** node            |
| tag             | **channel**, for the tag a signal is published on          |
| fact store      | **World State**, in the Facts Panel and the class names    |

---

## Get started

You need Unreal Engine 5.6, 5.7, or 5.8, and Visual Studio 2022 with C++20 support. SimpleCore is built and tested on Windows.

> **Already using SimpleQuest?** It comes with SimpleCore, so there is nothing to install. Don't add a second copy.

1. Clone or download this repository into your project's `Plugins/SimpleCore` folder.
2. Generate project files and build the **Development Editor** target.
3. Follow [Getting started](Docs/GettingStarted.md): a generator, a lamp, and one fact between them, built from an empty level in Blueprint, and then in C++.

---

## Documentation

| Page                                      | What it covers                                                                         |
|-------------------------------------------|----------------------------------------------------------------------------------------|
| [Getting started](Docs/GettingStarted.md) | Installation, and a first working example in Blueprint and in C++                      |
| [Recipes](Docs/Recipes.md)                | Which nodes to use for combat state, pickups, a defeated boss, saving, and a new game  |
| [Signals](Docs/Signals.md)                | Publishing, subscribing, payloads, publishing on several tags, and cleaning up         |
| [World state](Docs/WorldState.md)         | Facts, catch-up, the Observer component, and saving and loading                        |
| [Blueprint nodes](Docs/BlueprintNodes.md) | Every node on one page, and what takes C++                                             |
| [Troubleshooting](Docs/Troubleshooting.md)| What to check when an event doesn't run or a fact isn't there                          |
| [Editor tools](Docs/EditorTools.md)       | The Facts Panel, adding your own view to it, logging, and testing                      |
| [CHANGELOG](CHANGELOG.md)                 | What changed in each release                                                           |

---

## What it doesn't do

- **No networking.** The server and each client have their own bus and their own facts. Replicating either is up to your project.
- **No values, only counts.** A fact answers *is this true* and *how many times over*. Fuel levels, names, and positions belong in your own code.
- **No queue.** A handler runs inside the publish call, on the game thread, so it has finished by the time the call returns.
- **Not everything has a Blueprint node.** Publishing, subscribing, facts, and saving them all do. Making several fact changes as one, running your own code when a readiness hold ends, and binding a value to a subscription take C++. Each page says which.

---

## If you already use GameplayMessageRouter

The GameplayMessageRouter plugin from Epic's Lyra sample also sends typed messages by gameplay tag and can match on a parent tag. If that is all you need, you don't need SimpleCore. SimpleCore adds two things: publishing one event on several tags with a single call to each handler, and a fact store that catches late subscribers up. The two plugins can be used side by side.

---

## Status

SimpleCore is pre-1.0. The API can still change between minor versions, and the [CHANGELOG](CHANGELOG.md) says what changed.

It was built as the foundation of [SimpleQuest](https://github.com/TheGeebus/SimpleQuest), a game progression framework that sends its events and stores its state through it. Nothing in SimpleCore depends on SimpleQuest. Its automated tests run on Unreal Engine 5.6, 5.7, and 5.8.

---

## Community and contributing

Questions, bug reports, and feature requests are welcome on the [Simple Quest Discord](https://discord.gg/PN9kzPypeS) or as a GitHub issue. For a bug, include the engine version, a minimal reproduction, and the `LogSimpleCore` output at `Verbose`.

For anything beyond a small fix, please open an issue or a Discord thread before writing code. [CONTRIBUTING.md](CONTRIBUTING.md) covers what's in scope, what a pull request should carry, and how contributions are licensed.

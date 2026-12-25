# SimpleCore
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE) ![Unreal Engine](https://img.shields.io/badge/Unreal-5.6%20%7C%205.7%20%7C%205.8-dea309?style=flat&logo=unrealengine)

**Events and facts, addressed by gameplay tag, for Unreal Engine.** Free and MIT licensed.

A generator starts, and the lamps should come on. The generator shouldn't need a reference to every lamp, and a lamp that streams in a minute later should still know the power is on. SimpleCore handles both with two shared services that any system can reach:

- a **signal bus** for what just happened, and
- a **fact store** for what is true right now.

Both are addressed by gameplay tags, so the systems on either side only have to agree on a tag. Everything works from Blueprint and from C++.

---

## What you get

- **Publish without references.** One system publishes a struct on a tag, and any other system subscribes to that tag. Neither has to know the other exists, or be created first.
- **Listen to a whole branch.** A subscription to `Weather` hears `Weather.Storm` and `Weather.Storm.Lightning` too, and is told which one was published. Any subscription can be narrowed to its exact tag.
- **One event on several tags, heard once.** A storm in the north can be both `Weather.Storm` and `Region.North.Weather`. Publish it on both in one call, and something listening to both is still called only once.
- **Facts you can ask about.** Add a fact, check it, and remove it. Facts are counted, so two generators can both hold `Power.On`, and it stays true until the second one stops.
- **Late arrivals catch up.** An actor that spawns or streams in after the power came on is told so when it subscribes to the fact. The message is marked as a catch-up, so the lamp can light without playing its switch-on sound.
- **A component for the common case.** Put **Simple Core Observer** on an actor, list the facts it cares about, and bind two events. It subscribes, catches up, and cleans up after itself.
- **See it while it runs.** The Facts Panel lists every fact and its count during Play In Editor.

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

So use a signal for something that happens, like a lightning strike, and a fact for something that is so, like the power being on.

---

## Get started

You need Unreal Engine 5.6, 5.7, or 5.8, and Visual Studio 2022 or Xcode with C++20 support.

> **Already using SimpleQuest?** It comes with SimpleCore, so there is nothing to install. Don't add a second copy.

1. Clone or download this repository into your project's `Plugins/SimpleCore` folder.
2. Generate project files and build the **Development Editor** target.
3. Follow [Getting started](Docs/GettingStarted.md): a generator, a lamp, and one fact between them, first in Blueprint and then in C++.

---

## Documentation

| Page                                      | What it covers                                                                         |
|-------------------------------------------|----------------------------------------------------------------------------------------|
| [Getting started](Docs/GettingStarted.md) | Installation, and a first working example in Blueprint and in C++                      |
| [Signals](Docs/Signals.md)                | Publishing, subscribing, payloads, publishing on several tags, and cleaning up         |
| [World state](Docs/WorldState.md)         | Facts, catch-up, the Observer component, and saving and loading                        |
| [Editor tools](Docs/EditorTools.md)       | The Facts Panel, adding your own view to it, logging, and testing                      |
| [CHANGELOG](CHANGELOG.md)                 | What changed in each release                                                           |

---

## What it doesn't do

- **No networking.** The server and each client have their own bus and their own facts. Replicating either is up to your project.
- **No values, only counts.** A fact answers *is this true* and *how many times over*. Fuel levels, names, and positions belong in your own code.
- **No queue.** A handler runs inside the publish call, on the game thread, so it has finished by the time the call returns.

---

## If you already use GameplayMessageRouter

The GameplayMessageRouter plugin from Epic's Lyra sample also sends typed messages by gameplay tag and can match on a parent tag. If that is all you need, you don't need SimpleCore. SimpleCore adds two things: publishing one event on several tags with a single call to each handler, and a fact store that catches late subscribers up. The two plugins can be used side by side.

---

## Status

SimpleCore is pre-1.0. The API can still change between minor versions, and the [CHANGELOG](CHANGELOG.md) says what changed. It was built as the foundation of [SimpleQuest](https://github.com/TheGeebus/SimpleQuest), a game progression framework that sends its events and stores its state through it. Nothing in SimpleCore depends on SimpleQuest.

---

## Community and contributing

Questions, bug reports, and feature requests are welcome on the [Simple Quest Discord](https://discord.gg/PN9kzPypeS) or as a GitHub issue. For a bug, include the engine version, a minimal reproduction, and the `LogSimpleCore` output at `Verbose`.

For anything beyond a small fix, please open an issue or a Discord thread before writing code. [CONTRIBUTING.md](CONTRIBUTING.md) covers what's in scope, what a pull request should carry, and how contributions are licensed.

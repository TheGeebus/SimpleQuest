# Changelog

All notable changes to SimpleCore are documented here. Until its first release on its own, SimpleCore was released as part of SimpleQuest, and its earlier history is in [SimpleQuest's changelog](https://github.com/TheGeebus/SimpleQuest/blob/main/CHANGELOG.md).

---

## [Unreleased]

The first release of SimpleCore on its own. If you have it from SimpleQuest 0.9.2, this is what changed since then.

### Added

- **Readiness holds.** Code that fills the world state after play begins can hold back whatever starts watching facts until it's done, so it catches up on all of them. Observer components wait, and so do events bound with **Subscribe To Fact Added** or **Subscribe To Fact Removed**. Blueprint has **Add Readiness Hold**, **Release Readiness Hold**, and **Is State Ready**. See [When the facts arrive late](Docs/WorldState.md#when-the-facts-arrive-late).

- **Clear All Facts.** Removes every fact in one call, for a new game or a return to the main menu. Facts outlive a level change, and removing them all took C++ before. See [Starting over](Docs/WorldState.md#starting-over).

- **Facts can be saved and loaded from Blueprint.** **Get All Facts** and **Restore Facts** are nodes now. See [Saving and loading](Docs/WorldState.md#saving-and-loading).

- **Several facts can change as one.** In C++, `FScopedFactChanges` holds back the events of every fact change made inside it until the last one is done. See [When others are told](Docs/WorldState.md#when-others-are-told).

- **A tool can hear every publish and every fact write.** In C++, `USignalSubsystem::OnMessagePublished` is called once for every signal, whatever tag it is on, and `UWorldStateSubsystem::OnFactWritten` once for every change to a fact's count, in the order the changes were made. They are for a log, a replay, or a network mirror. See [Hearing every publish](Docs/Signals.md#hearing-every-publish) and [Hearing every write](Docs/WorldState.md#hearing-every-write).

- **One object can listen for many things.** In C++, `SubscribeMessage` has a form that takes one more value and hands it back to the handler on every call. An object that keeps rows as data subscribes once per row with the row's key, and each call says which row it is for. Each bound value is its own handler, so a signal calls the function once for each row it reaches. `SubscribeToFactAdded` and `SubscribeToFactRemoved` take a bound value the same way, and each bound value is caught up on its own on the facts that are already true. See [One object listening for many things](Docs/Signals.md#one-object-listening-for-many-things).

- **Documentation.** SimpleCore has its own README and docs: a first example built from an empty level, recipes, a page for signals and one for world state, a list of every Blueprint node, and a troubleshooting page.

### Changed

- **Signal routing has two choices now, Exact Match and Descendants.** Ancestors and Bidirectional are gone. They were never finished: Ancestors acted like Exact Match, and Bidirectional like Descendants. Saved Blueprints that used them switch to the one they already acted like. **This is a breaking change if your C++ names `ESignalRoutingMode::Ancestors`, `ESignalRoutingMode::Bidirectional`, `IncludesAncestors`, or `ESignalSubscriberRouting`,** an enum nothing used, which is gone as well.

- **Subscribe To Fact Added and Subscribe To Fact Removed hand your event the fact's tag.** Subscribe To Fact Added's event also gets **Catch Up**. Before, both handed over a payload to unpack with Get Instanced Struct Value. **This is a breaking change for a Blueprint that binds an event to either node:** change the event's inputs to **Fact Tag**, plus **Catch Up** for Subscribe To Fact Added. In C++, `SubscribeToFactAddedDynamic` takes the new `FOnWorldStateFactAdded`.

- **Up to eight Facts Panels can be open at once.** There was no limit before.

### Fixes

- **A node that can't reach a game says so.** Called from an object that isn't part of a running game, or in a game instance's Init event, a SimpleCore node did nothing and logged nothing. It now logs a Warning that names the node and the object. Unsubscribe Listener and Unsubscribe From Channel stay quiet, because they run while things are being torn down, and so does every node in the editor outside play.

- **Restore Facts keeps only facts.** A map entry with no tag, or with a count below one, went into the store as it was. Clear Fact and Clear All Facts then announced it as removed when it had never been true, and a negative count absorbed the Add Fact calls that followed. Those entries are now left out, and a Warning names them.

- **An event could be lost when one function listened for two event types.** If the first subscription skipped an event because it was the wrong type, the bus still counted the function as called, and skipped the subscription that wanted it.

- **A function subscribed twice to the same tag is called once per event.** It was called twice when the event went out on a single tag.

- **Catching up tells each handler about a fact once.** A handler watching both `Power` and `Power.On` was told twice that `Power.On` was already true. Subscribing again after unsubscribing still tells it afresh.

- **A handler that changes facts while catching up hears about it.** A fact it added under the tag it was subscribing to never reached it, and a fact it removed could still be reported as true. An Observer component also missed On Fact Removed for it.

- **A handler can stop watching while it's being caught up.** An Observer entry removed from inside its own catch-up went on watching. So did a later entry in the list, and an entry added again with new settings kept its old ones as well.

- **A handler that subscribes while an event is going out isn't called for that event.** It was, if it subscribed to a tag further up, and it could be told twice about the same fact.

- **SimpleCore can be packaged on its own.** Unreal's plugin packaging stopped on properties without a category and on two missing includes. A package now includes the docs and the license too.

- **The Facts Panel shows the server's facts when you play with several players.** It could show a client's.

- **Each docked Facts Panel remembers its own view after a restart.** Closing the first of two and restarting the editor made the other forget which view it was showing. If you already have several docked, close them and open them again once.

- **Closing a Facts Panel clears the settings of any view in it,** including views added by other plugins.

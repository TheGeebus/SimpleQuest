# Changelog

All notable changes to SimpleCore are documented here. Until its first release on its own, SimpleCore was released as part of SimpleQuest, and its earlier history is in [SimpleQuest's changelog](https://github.com/TheGeebus/SimpleQuest/blob/main/CHANGELOG.md).

---

## [Unreleased]

The first release of SimpleCore on its own. If you have it from SimpleQuest 0.9.2, this is what changed since then.

### Added

- **Readiness holds.** Code that fills the world state after play begins can hold Observer components back until it's done, so they catch up on all the facts. See [When the facts arrive late](Docs/WorldState.md#when-the-facts-arrive-late).

- **Several facts can change as one.** In C++, `FScopedFactChanges` holds back the events of every fact change made inside it until the last one is done. See [When others are told](Docs/WorldState.md#when-others-are-told).

- **Documentation.** SimpleCore has its own README and docs.

### Changed

- **Signal routing has two choices now, Exact Match and Descendants.** Ancestors and Bidirectional are gone. They were never finished: Ancestors acted like Exact Match, and Bidirectional like Descendants. Saved Blueprints that used them switch to the one they already acted like. **This is a breaking change if your C++ names `ESignalRoutingMode::Ancestors`, `ESignalRoutingMode::Bidirectional`, `IncludesAncestors`, or `ESignalSubscriberRouting`,** an enum nothing used, which is gone as well.

- **Up to eight Facts Panels can be open at once.** There was no limit before.

### Fixes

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

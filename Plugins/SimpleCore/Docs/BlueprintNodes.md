# Blueprint nodes

*Part of the [SimpleCore documentation](../README.md#documentation).*

Every node SimpleCore adds, on one page. Right-click in a graph and type a node's name to find it. None of them needs a target wired: each one finds SimpleCore through the Blueprint it is in.

---

## Signals

Under **SimpleCore > Signals**. [Signals](Signals.md) explains them.

| Node                             | What it does                                                                                     |
|----------------------------------|--------------------------------------------------------------------------------------------------|
| **Publish Message**              | Publishes a signal on a tag. The payload is optional                                             |
| **Publish Message On Channels**  | Publishes one signal on several tags. An event that hears more than one of them runs once        |
| **Subscribe Message**            | Runs your event for every signal on a tag and on the tags beneath it                             |
| **Subscribe Message Of Type**    | The same, for one payload type only                                                              |
| **Unsubscribe Listener**         | Removes everything a Blueprint subscribed to, fact events included                               |
| **Unsubscribe From Channel**     | Removes everything a Blueprint subscribed to on one tag, and returns how many that was           |

---

## World state

Under **SimpleCore > World State**. [World state](WorldState.md) explains them.

| Node                          | What it does                                                                                        |
|-------------------------------|-----------------------------------------------------------------------------------------------------|
| **Add Fact**                  | Raises a fact's count by one                                                                        |
| **Remove Fact**               | Lowers a fact's count by one                                                                        |
| **Clear Fact**                | Removes a fact whatever its count                                                                   |
| **Clear All Facts**           | Removes every fact                                                                                  |
| **Has Fact**                  | True while the fact's count is above zero                                                           |
| **Get Fact Value**            | The fact's count, or 0                                                                              |
| **Subscribe To Fact Added**   | Runs your event when a fact becomes true, and at once for each one that already is                  |
| **Subscribe To Fact Removed** | Runs your event when a fact stops being true                                                        |
| **Get All Facts**             | A copy of every fact and its count, for saving                                                      |
| **Restore Facts**             | Replaces every fact with the ones you give it, for loading                                          |
| **Add Readiness Hold**        | Says the facts are still being loaded, so whatever starts watching them waits                       |
| **Release Readiness Hold**    | Ends that wait                                                                                      |
| **Is State Ready**            | True while no readiness hold is in place                                                            |

---

## Tags

Under **SimpleCore > Tags**.

| Node                       | What it does                                                             |
|----------------------------|--------------------------------------------------------------------------|
| **Get Direct Parent Tag**  | The tag one level up: `Weather.Storm` for `Weather.Storm.Lightning`       |

---

## The Observer component

Add **Simple Core Observer** to an actor from the **Add** button in its Components panel. [Reacting to facts](WorldState.md#reacting-to-facts) explains it.

| On the component          | What it is                                                                                     |
|---------------------------|------------------------------------------------------------------------------------------------|
| **Observed Facts**        | The tags to watch, each with **Observe Added**, **Observe Removed**, and **Routing**           |
| **On Fact Added**         | An event with **Fact Tag** and **Catch Up**. Runs when a watched fact becomes true             |
| **On Fact Removed**       | An event with **Fact Tag**. Runs when a watched fact stops being true                          |
| **Add Observed Fact**     | Starts watching another tag during play                                                        |
| **Remove Observed Fact**  | Stops watching a tag                                                                           |
| **Register Fact Observer**| Subscribes every entry again, and catches up again                                             |

---

## What takes C++

| In C++                                              | What it does                                                         |
|-----------------------------------------------------|----------------------------------------------------------------------|
| `FScopedFactChanges`                                | Changes several facts as one. See [When others are told](WorldState.md#when-others-are-told) |
| `CallWhenStateReady`                                | Runs your own code when the last readiness hold is released          |
| `UnsubscribeMessage`                                | Removes one subscription by its handle                               |
| `SubscribeMessage<T>` and `SubscribeRawMessage<T>`  | Subscriptions whose handler takes your payload type directly         |
| A subscription with a bound value                   | Tells one object which of its rows each call is for. `SubscribeMessage<T>`, `SubscribeToFactAdded`, and `SubscribeToFactRemoved` each have the form. See [One object listening for many things](Signals.md#one-object-listening-for-many-things) |

---

## When a node does nothing

A node called from something that isn't part of a running game has nothing to act on.

- **In an object with no world, or in a game instance's Init event,** the node does nothing and logs a Warning that names it. The Init event runs before SimpleCore exists, so use a Begin Play instead.
- **In the editor, outside play,** such as a Construction Script, the node does nothing and stays quiet.
- **Unsubscribe Listener and Unsubscribe From Channel** never log, because they run while things are shutting down.

[Troubleshooting](Troubleshooting.md) has more.

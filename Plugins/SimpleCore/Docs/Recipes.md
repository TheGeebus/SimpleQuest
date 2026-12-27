# Recipes

*Part of the [SimpleCore documentation](../README.md#documentation).*

Short answers to "how would I use this for...". Each one names the nodes and where they go. [Getting started](GettingStarted.md) builds the first of them step by step, and [Blueprint nodes](BlueprintNodes.md) lists every node.

Deciding between the two halves comes down to one question. If it happens and is over, publish a **signal**. If it stays true for a while, add a **fact**.

---

## Lights that follow the power

*Something is on or off, and other things should match it, even ones that appear later.*

- **The generator:** **Add Fact** `Power.On` when it starts, and **Remove Fact** `Power.On` when it stops.
- **Each lamp:** a **Simple Core Observer** component watching `Power.On`. Light up in **On Fact Added**, and go dark in **On Fact Removed**.

A lamp that spawns while the power is on is told so as it starts, with **Catch Up** set. This is the example in [Getting started](GettingStarted.md).

---

## A sound for every pickup

*Something happens and is over. Whoever is listening should hear it, with some data.*

- **The item:** **Publish Message** on `Item.PickedUp` when it is collected. To say which item, make a struct for it and wire it into **Payload** through **Make Instanced Struct**.
- **The HUD, the audio manager, a quest:** **Subscribe Message** on `Item.PickedUp` in Begin Play, and **Unsubscribe Listener** in End Play.

Nothing hears a pickup that happened before it subscribed. See [Signals](Signals.md#in-blueprint).

---

## A marker while the player is in combat

*Several things can make the same fact true, and it should stay true until the last of them stops.*

- **Each enemy:** **Add Fact** `Player.InCombat` when it notices the player, and **Remove Fact** `Player.InCombat` when it dies or gives up. Each enemy removes it once for each time it added it.
- **The widget:** in **Event Construct**, **Subscribe To Fact Added** on `Player.InCombat` to show the marker and **Subscribe To Fact Removed** to hide it. In **Event Destruct**, **Unsubscribe Listener**.

The marker shows when the first enemy joins and hides when the last one leaves. **Get Fact Value** gives the number of enemies in the fight.

---

## Remembering that the boss is dead

*Something happened once, and the game should know it from then on.*

- **The boss:** **Add Fact** `Boss.Dragon.Defeated` when it dies. Nothing ever removes it.
- **Whatever depends on it,** such as the door behind the boss or the spawner that would bring it back: a **Simple Core Observer** watching `Boss.Dragon.Defeated`. Open the door, or skip the spawn, in **On Fact Added**.

Because the fact is in the store, it is saved along with the others in the next recipe.

---

## Saving and loading

- **In your Save Game class:** a Map variable from **Gameplay Tag** to **Integer**.
- **To save:** set that variable from **Get All Facts**, and then save the game as usual.
- **To load:** load the game as usual, and pass the variable to **Restore Facts** in a Begin Play that runs as the level starts.

Restore Facts tells no one. The things that watch facts catch up as they start, so they need no code of their own for loading. See [Saving and loading](WorldState.md#saving-and-loading).

---

## Starting a new game

- **In the main menu,** before the first level opens: **Clear All Facts**.

Facts outlive a level change, so without this the new game starts with the last game's facts. See [Starting over](WorldState.md#starting-over).

---

## One listener for a whole area

*Many things report under one tag, and one thing wants all of them.*

- **Each sensor:** **Publish Message** on its own tag, such as `Alarm.North.Door` or `Alarm.North.Window`.
- **The security desk:** one **Subscribe Message** on `Alarm`. Its event's **Matched Channel** pin says which tag was published.

A subscription hears its own tag and everything beneath it. The same goes for facts: an Observer watching `Region.North` hears every fact under it, and **Fact Tag** says which one.

---

## A save that takes a while to load

*The facts can't be in place before the level's actors start.*

- **When loading starts,** in a Begin Play that runs as the level starts: **Add Readiness Hold** with a name such as `SaveLoad`.
- **When the save has loaded:** **Restore Facts**, and then **Release Readiness Hold** with the same name.

Observer components, and events bound with Subscribe To Fact Added or Subscribe To Fact Removed, wait for the release and then catch up on the loaded facts. See [When the facts arrive late](WorldState.md#when-the-facts-arrive-late).

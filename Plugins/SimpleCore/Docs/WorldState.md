# World state

*Part of the [SimpleCore documentation](../README.md#documentation).*

World state is a list of facts. A fact is a gameplay tag with a count, and it is true while the count is above zero. Any system can add one, and any system can ask. The store is `UWorldStateSubsystem`, a game instance subsystem, so facts survive a level change. SimpleCore never clears them for you: see [Starting over](#starting-over).

---

## Adding and removing

| Node or function     | What it does                                                                     |
|----------------------|----------------------------------------------------------------------------------|
| **Add Fact**         | Raises the count by one                                                          |
| **Remove Fact**      | Lowers the count by one. Does nothing if the fact isn't there                    |
| **Clear Fact**       | Removes the fact whatever its count                                              |
| **Clear All Facts**  | Removes every fact                                                               |
| **Has Fact**         | True while the count is above zero                                               |
| **Get Fact Value**   | The count, or 0                                                                  |

The count lets several systems hold the same fact. If two generators each add `Power.On`, one of them stopping leaves it true.

Asking about a tag checks that exact tag. **Has Fact** on `Power` is false when only `Power.On` has been added.

Anything watching a fact is told when it becomes true and when it stops being true, and not about the counts in between. You can leave the **Broadcast Mode** pin alone: [When others are told](#when-others-are-told) covers what it changes.

### Starting over

Facts outlive a level change, so a new game started from the main menu begins with the last game's facts unless something removes them. **Clear All Facts** removes every fact in one call.

Subscribers are told about each fact that was removed, after all of them are gone, so a handler never finds some of the old facts still true. Tick **Suppress Broadcast** to tell no one.

It removes every fact in the store, whichever plugin added it. If another system keeps state of its own in step with its facts, start over through that system's own nodes instead.

---

## Reacting to facts

### With the Observer component

**Simple Core Observer** goes on any actor. Under **Observed Facts**, list the tags to watch. Each has three settings:

| Setting              | Default     | What it does                                                                          |
|----------------------|-------------|---------------------------------------------------------------------------------------|
| **Observe Added**    | On          | Fire **On Fact Added** for this tag                                                   |
| **Observe Removed**  | On          | Fire **On Fact Removed** for this tag                                                 |
| **Routing**          | Descendants | Watch everything beneath the tag as well, or **Exact Match** for the tag alone        |

All the tags share the same two events, and each event says which fact it was, so switch on **Fact Tag** if you watch several.

The component starts watching one tick after Begin Play, which gives the actor's own Begin Play time to finish first. It unsubscribes in End Play. To change what it watches during play, call **Add Observed Fact** and **Remove Observed Fact** on it.

### With a subscription

**Subscribe To Fact Added** and **Subscribe To Fact Removed** do the same job without a component, which is what a widget needs. Your event receives **Fact Tag**, and Subscribe To Fact Added's also receives **Catch Up**, the same as the component's events. In C++, both are functions on `UWorldStateSubsystem`; [Getting started](GettingStarted.md#in-c) shows them. They are ordinary subscriptions on the [signal bus](Signals.md), so clean them up with **Unsubscribe Listener**.

---

## Catching up

Subscribe To Fact Added calls you for every matching fact that is already true, and then for each one that becomes true later. The Observer component does the same. The first kind has `bCatchUp` set, which appears as **Catch Up** on your event:

- **False** means the fact just became true.
- **True** means it was already true when you subscribed.

Set state either way, and skip sounds and effects when it's true.

A few details:

- The catch-up runs inside the subscribe call. If you subscribe in Begin Play, anything your handler uses has to be ready before that. The one exception is a [readiness hold](#when-the-facts-arrive-late): a Blueprint event subscribed during one is caught up when the hold is released.
- A handler is told about each fact once, as with live events. If one handler watches both `Power` and `Power.On`, it is told once that `Power.On` is true. To be told again, unsubscribe and subscribe again. On the component, **Register Fact Observer** does that for every entry.
- In C++, `SubscribeToFactAdded` and `SubscribeToFactRemoved` can take a bound value, as [`SubscribeMessage` can](Signals.md#one-object-listening-for-many-things). Each bound value is its own handler, so each is caught up on its own: subscribing a second row tells that row every matching fact that is already true.
- A handler can stop watching while it is being caught up, with **Remove Observed Fact** on the component or **Unsubscribe From Channel** for a subscription. It gets nothing more, not even the rest of the catch-up. In C++, `SubscribeToFactAdded` can also give you the handle before the first call: pass a pointer to it as the last argument.
- Removals aren't replayed. Nearly every tag is absent at any moment, so there would be nothing useful to report. If you need to know that something *was* true once, give that its own fact, and never remove it.
- Subscribing to a fact's tag with the plain **Subscribe Message** node gives you no catch-up.

---

## Saving and loading

**Get All Facts** gives you a copy of every fact and its count, and **Restore Facts** puts a copy back.

In Blueprint, give your Save Game class a Map variable from **Gameplay Tag** to **Integer**. Set it from Get All Facts before you save the game, and pass it to Restore Facts after you load one.

In C++, copy the facts into your save game:

```cpp
UPROPERTY()
TMap<FGameplayTag, int32> Facts;    // in your USaveGame class

SaveGame->Facts = WorldState->GetAllFacts();
```

And put them back when you load:

```cpp
WorldState->RestoreFacts(SaveGame->Facts);
```

Restore Facts replaces every fact at once and publishes nothing, because loading a save isn't a series of things happening. So anything already subscribed isn't told. Restore first and let your actors subscribe afterward, and the catch-up tells them what they need.

An entry with no tag, or with a count below one, isn't a fact. Restore Facts leaves it out and logs a Warning that names it.

How early is early enough:

- Observer components start watching one tick after Begin Play, so a restore in any Begin Play that runs as the level starts is in time for all of them.
- An event you subscribe yourself in a Begin Play may run before or after another actor's Begin Play. Subscribe after the restore in the same graph, or use the component.
- A game instance's **Init** event is too early. SimpleCore's subsystems don't exist until it has finished, so the nodes do nothing there and log a Warning. In C++, an override of `UGameInstance::Init` can restore once `Super::Init()` has returned.

Decide what each fact means before you save it. *The bridge was repaired* belongs in a save. *The game is paused* doesn't, and would load a game that looks stuck.

If a save takes several frames to load, so the facts can't be in place before your actors start, see [When the facts arrive late](#when-the-facts-arrive-late).

---

## Advanced

Nothing above depends on this section. Read it when you need one of these:

- [When others are told](#when-others-are-told): telling subscribers about every count change, or about none, and changing several facts as one.
- [When the facts arrive late](#when-the-facts-arrive-late): holding back whatever watches facts until a slow load has finished.
- [Hearing every write](#hearing-every-write): for a tool that records or mirrors the facts.

### When others are told

By default, subscribers are told when a fact becomes true (0 to 1) and when it stops being true (1 to 0), and not about the counts in between. **Broadcast Mode** changes that for a single Add Fact or Remove Fact call:

- **Boundary Only**, the default.
- **Always** tells them on every call.
- **Suppress** tells no one.

Clear Fact has a **Suppress Broadcast** option instead. The count has already changed by the time anyone is told, so a handler that asks gets the new answer.

Sometimes several facts change together, and nobody should hear about one before all of them have changed. In C++, put the calls inside an `FScopedFactChanges`:

```cpp
{
    FScopedFactChanges Together(WorldState);
    WorldState->RemoveFact(Tag_Door_Closed);
    WorldState->AddFact(Tag_Door_Open);
}   // both are published here, in this order
```

A handler for either one then finds the door open, and not closed.

### When the facts arrive late

Sometimes the facts can't be ready before your actors are, for example when a save loads in the background or a client gets its facts from the server. A **readiness hold** tells whatever starts watching facts to wait: Observer components, and events bound with Subscribe To Fact Added or Subscribe To Fact Removed.

In Blueprint, call **Add Readiness Hold** with a name of your choosing when you start loading. A Begin Play that runs as the level starts is early enough. Call **Release Readiness Hold** with the same name once the facts are in. **Is State Ready** is true while no hold is in place.

In C++:

```cpp
WorldState->AddReadinessHold(TEXT("SaveLoad"));       // before the actors begin play

// ... later, when the save has loaded:
WorldState->RestoreFacts(SaveGame->Facts);
WorldState->ReleaseReadinessHold(TEXT("SaveLoad"));   // whatever was waiting starts watching, and catches up
```

Several systems can hold at once, each under its own name. The waiting ends when the last hold is released. Whatever was already watching before the hold was taken isn't affected.

What waiting means for each:

- **An Observer component** doesn't register until the release. Then it registers and catches up.
- **An event bound with Subscribe To Fact Added** is subscribed straight away and hears nothing during the hold. At the release it is told every matching fact that is true, with **Catch Up** set, and from then on it hears changes as they happen. Unsubscribing during the hold ends it like any other subscription.
- **An event bound with Subscribe To Fact Removed** also hears nothing during the hold, and starts at the release.

The C++ functions `SubscribeToFactAdded` and `SubscribeToFactRemoved` don't wait. If you call them while a hold may be in place, use `CallWhenStateReady`, which runs your code now if nothing is held, or when the last hold is released:

```cpp
ReadyHandle = WorldState->CallWhenStateReady(this, [this]() { SubscribeToPower(); });
```

Pass the returned handle to `CancelWhenStateReady` in End Play.

### Hearing every write

A tool that records or mirrors the facts needs every change to a count, in the order the changes were made. In C++, bind `OnFactWritten`:

```cpp
WorldState->OnFactWritten.AddUObject(this, &UMyRecorder::OnFactWritten);

void UMyRecorder::OnFactWritten(FGameplayTag Tag, int32 NewCount, bool bPublishes)
{
    // NewCount is the count after the change, and zero when the fact is gone.
}
```

It is called at the moment of each change, even inside an `FScopedFactChanges`, where the fact events wait for the scope to end. `bPublishes` says whether subscribers will be told about this change. Restore Facts calls it once for each fact whose count is different afterward.

Don't change a fact from the handler. Gameplay code subscribes to a fact instead.

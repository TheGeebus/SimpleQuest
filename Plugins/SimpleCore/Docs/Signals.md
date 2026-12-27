# Signals

*Part of the [SimpleCore documentation](../README.md#documentation).*

A signal is a struct published on a gameplay tag. The signal bus calls everything subscribed to that tag, or to a tag above it, and then the signal is gone. The bus is `USignalSubsystem`, a game instance subsystem, so it keeps its subscriptions for as long as the game runs.

A new subscriber hears only what is published after it subscribes. If it needs to know what is already true, that's a job for a [fact](WorldState.md).

---

## In Blueprint

The nodes are under **SimpleCore > Signals**.

### A signal with nothing attached

Lightning strikes, and anything that cares should hear it. First make a tag for it, such as `Weather.Lightning`, the way [Getting started](GettingStarted.md#1-make-a-tag) does.

In the Blueprint that makes the lightning:

1. Add **Publish Message** where the strike happens.
2. Set **Channel** to `Weather.Lightning`, and leave **Payload** unwired.

In each Blueprint that reacts to it:

1. From **Event BeginPlay**, add **Subscribe Message**, and set **Channel** to `Weather.Lightning`.
2. Drag from the **On Signal Received** pin and choose **Add Custom Event**. The new event runs each time the signal is published, so the thunder goes there.
3. From **Event End Play**, add **Unsubscribe Listener**.

The Blueprint that publishes holds no reference to the ones that listen, and they hold none to it.

### Attaching data

A payload is a struct. Give it a field for each thing the listeners need, such as the place the lightning struck.

- **To send it,** add the engine's **Make Instanced Struct** node, wire your struct into it, and wire its result into **Payload**.
- **To read it,** pass your event's **Payload** pin to **Get Instanced Struct Value**. It gives you the struct back, and tells you whether the payload was the type you asked for.

### The nodes

- **Publish Message** takes a tag and a payload.
- **Subscribe Message** calls your event for everything on the tag. The event receives **Matched Channel**, the published tag, and **Payload**.
- **Subscribe Message Of Type** calls your event only for the payload type you pick. It lists C++ structs derived from `FSignalEventBase`. A struct made in Blueprint can be a payload, but it can't derive from a C++ struct, so it isn't in the list. Use Subscribe Message for those.

[Blueprint nodes](BlueprintNodes.md) lists every node on one page.

The nodes find the bus through the world of the object you call them from. In an object that has no world, they do nothing and log a Warning that names the node. The same goes for a game instance's **Init** event, which runs before the bus exists. In the editor, outside play, they do nothing and stay quiet.

---

## In C++

A payload can be any `USTRUCT`:

```cpp
#include "Events/SignalEventBase.h"

USTRUCT(BlueprintType)
struct FDoorOpenedEvent : public FSignalEventBase
{
    GENERATED_BODY()

    UPROPERTY(BlueprintReadWrite)
    TObjectPtr<AActor> OpenedBy = nullptr;
};
```

`FSignalEventBase` is an empty struct, and deriving from it is optional. It puts your struct in the list on Blueprint's **Subscribe Message Of Type** node.

Publish from anywhere that can reach the game instance:

```cpp
#include "Subsystems/SignalSubsystem.h"

USignalSubsystem* Signals = GetGameInstance()->GetSubsystem<USignalSubsystem>();

FDoorOpenedEvent Event;
Event.OpenedBy = Visitor;
Signals->PublishMessage(FGameplayTag::RequestGameplayTag(TEXT("Vault.Door.Side")), Event);
```

Subscribe with a member function that takes the tag and your payload type:

```cpp
// Hears Vault.Door.Main, Vault.Door.Side, and anything else under Vault.Door.
Signals->SubscribeMessage<FDoorOpenedEvent>(
    FGameplayTag::RequestGameplayTag(TEXT("Vault.Door")), this, &AVaultAlarm::HandleDoorOpened);

void AVaultAlarm::HandleDoorOpened(FGameplayTag Channel, const FDoorOpenedEvent& Event)
{
    // Channel is the tag that was published, such as Vault.Door.Side.
}
```

The handler is called only for `FDoorOpenedEvent` and structs derived from it. Other payloads on the same tag are skipped.

Two more calls cover payloads whose exact type you don't know:

- `SubscribeRawMessage<T>` calls you for the same payloads, but hands you the `FInstancedStruct`, so a derived struct keeps its own fields.
- `PublishRawMessage` publishes an `FInstancedStruct` you already have, such as one you are passing on.

---

## Exact tag or whole branch

Every subscribe call takes a routing mode:

| Mode                      | A subscription to `Weather.Storm` hears           |
|---------------------------|---------------------------------------------------|
| **Descendants** (default) | `Weather.Storm` and everything beneath it         |
| **Exact Match**           | `Weather.Storm` only                              |

In C++ it is the last argument: `ESignalRoutingMode::ExactMatch`.

---

## Called once per event

If one of your functions is subscribed to both `Weather` and `Weather.Storm`, a signal on `Weather.Storm` reaches it twice over. The bus calls it once. The same goes for a function subscribed to one tag twice. Two different functions on the same object are both called.

---

## One event on several tags

Some events belong to more than one branch. A storm in the north is weather, and it is also something happening in the north. Published separately on each tag, it is two events, and anything listening to both branches hears it twice. **Publish Message On Channels** makes it one:

```cpp
Signals->PublishMessageOnChannels({ StormTag, NorthWeatherTag }, Event);
```

```
Published on Weather.Storm and Region.North.Weather

subscribed to Weather           called once, with Weather.Storm
subscribed to Region.North      called once, with Region.North.Weather
one function on both            called once, with Weather.Storm - the first tag in the list
```

The tag a handler receives says how the event reached it. If handlers need to know exactly what the event is about, put that in the payload, which is the same for everyone.

To have the event delivered separately for every tag, set **All Channels** (`bAllChannels`). That is mainly useful for debugging tools.

---

## Unsubscribing

| Call                                | What it removes                                         |
|-------------------------------------|---------------------------------------------------------|
| **Unsubscribe Listener**            | Everything the object is subscribed to                  |
| **Unsubscribe From Channel**        | Everything the object has on one tag                    |
| `UnsubscribeMessage` (C++ only)     | One subscription, using the handle Subscribe returned   |

Call **Unsubscribe Listener** in End Play, or in Destruct for a widget. The bus never calls an object that has been destroyed, but it keeps the leftover subscription until you remove it, and an actor that has ended play can still be called until it is destroyed.

---

## Order and timing

- Handlers run inside the publish call. When it returns, every handler has finished.
- Subscribers on the published tag are called first, then those on its parent, and so on up. On the same tag, they are called in the order they subscribed.
- A handler can publish, subscribe, and unsubscribe. A subscriber removed while a signal is being delivered may still be called for that one signal. One added while it is being delivered isn't.
- Use the bus on the game thread only.

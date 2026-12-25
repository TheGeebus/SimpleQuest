# Getting started

*Part of the [SimpleCore documentation](../README.md#documentation).*

This page installs SimpleCore and builds one small example: a generator that turns the power on, and a lamp that lights up, even if it spawns after the generator started.

## Requirements

- Unreal Engine 5.6, 5.7, or 5.8. An older engine stops the build with a message saying so.
- Visual Studio 2022 (Windows) or Xcode (Mac) with C++20 support.

## Install

If your project already has SimpleQuest, it already has SimpleCore. Skip to [the example](#1-make-a-tag).

1. Clone this repository into your project's `Plugins/SimpleCore` folder, or download the ZIP and extract it there. `SimpleCore.uplugin` should end up directly inside `Plugins/SimpleCore`.
2. If your project has no C++ code, add a class with **Tools > New C++ Class** first. Unreal needs a C++ project to build a plugin from source.
3. Right-click your `.uproject` file, select **Generate Visual Studio project files**, and build the **Development Editor** target.
4. Open the project. If **Simple Core** isn't enabled in **Edit > Plugins**, enable it and restart.

---

## In Blueprint

### 1. Make a tag

In **Project Settings > Gameplay Tags**, add the tag `Power.On`. Facts and signals both use ordinary gameplay tags, so there is nothing else to declare.

### 2. The generator adds a fact

In your generator Blueprint, when it starts, call **Add Fact** with the tag `Power.On`. When it stops, call **Remove Fact** with the same tag.

Facts are counted. With two generators running, the count is 2, and the power stays on until both have stopped.

### 3. The lamp watches it

1. Add the **Simple Core Observer** component to your lamp Blueprint.
2. In the component's details, add `Power.On` to **Observed Facts**. Leave its settings as they are.
3. Bind the component's **On Fact Added** event, and turn the light on.
4. Bind **On Fact Removed**, and turn the light off.

### 4. Try it

Press Play and start the generator: the lamp lights. Now spawn a second lamp while the generator is running. It lights as well, because the component tells it about facts that are already true.

On Fact Added has a **Catch Up** pin that is true in that second case. Use it to skip things that belong to the moment itself, such as a switch-on sound.

To see the fact, open **Window > Developer Tools > Debug > Facts Panel** and pick **World State**.

---

## In C++

Add `"SimpleCore"` and `"GameplayTags"` to the dependencies in your module's `Build.cs`. If your code is in a plugin, list `SimpleCore` in the `Plugins` section of its `.uplugin` too.

The generator:

```cpp
#include "Engine/GameInstance.h"
#include "Subsystems/WorldStateSubsystem.h"

void AGenerator::SetRunning(const bool bNewRunning)
{
    if (bRunning == bNewRunning) return;
    bRunning = bNewRunning;

    UWorldStateSubsystem* WorldState = GetGameInstance()->GetSubsystem<UWorldStateSubsystem>();
    const FGameplayTag PowerOn = FGameplayTag::RequestGameplayTag(TEXT("Power.On"));

    if (bRunning) { WorldState->AddFact(PowerOn); }
    else          { WorldState->RemoveFact(PowerOn); }
}
```

The lamp:

```cpp
#include "Engine/GameInstance.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"

void ALamp::BeginPlay()
{
    Super::BeginPlay();

    UWorldStateSubsystem* WorldState = GetGameInstance()->GetSubsystem<UWorldStateSubsystem>();
    const FGameplayTag PowerOn = FGameplayTag::RequestGameplayTag(TEXT("Power.On"));

    // If the power is already on, HandlePowerOn runs before this call returns.
    WorldState->SubscribeToFactAdded(PowerOn, this, &ALamp::HandlePowerOn);
    WorldState->SubscribeToFactRemoved(PowerOn, this, &ALamp::HandlePowerOff);
}

void ALamp::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    // Drops every subscription this lamp has, on every tag.
    if (USignalSubsystem* Signals = GetGameInstance()->GetSubsystem<USignalSubsystem>())
    {
        Signals->UnsubscribeListener(this);
    }
    Super::EndPlay(EndPlayReason);
}

void ALamp::HandlePowerOn(FGameplayTag FactTag, const FWorldStateFactAddedEvent& Event)
{
    SetLit(true);
    if (!Event.bCatchUp) { PlaySwitchOnSound(); }
}

void ALamp::HandlePowerOff(FGameplayTag FactTag, const FWorldStateFactRemovedEvent& Event)
{
    SetLit(false);
}
```

The handlers are ordinary member functions. They don't need `UFUNCTION`.

---

## Next

- [Signals](Signals.md): sending events of your own.
- [World state](WorldState.md): more on facts, and how to save them.

# Getting started

*Part of the [SimpleCore documentation](../README.md#documentation).*

This page installs SimpleCore and builds one small example from an empty level: a generator that turns the power on, and a lamp that lights up, even if it appears after the generator started. The Blueprint version comes first, and the same thing in C++ follows it.

## Requirements

- Unreal Engine 5.6, 5.7, or 5.8. An older engine stops the build with a message saying so.
- Visual Studio 2022 with the **Game development with C++** workload. SimpleCore is built and tested on Windows.

## Install

If your project already has SimpleQuest, it already has SimpleCore. Skip to [the example](#1-make-a-tag).

1. Clone this repository into your project's `Plugins/SimpleCore` folder, or download the ZIP and extract it there. `SimpleCore.uplugin` should end up directly inside `Plugins/SimpleCore`.
2. If your project has no C++ code, add a class with **Tools > New C++ Class** first. Unreal needs a C++ project to build a plugin from source. You won't have to write any C++ yourself.
3. Right-click your `.uproject` file, select **Generate Visual Studio project files**, and build the **Development Editor** target.
4. Open the project. If **Simple Core** isn't enabled in **Edit > Plugins**, enable it and restart.

---

## In Blueprint

### 1. Make a tag

In **Project Settings > Project > GameplayTags**, add the tag `Power.On`. Facts and signals both use ordinary gameplay tags, so there is nothing else to declare.

### 2. Make the generator

The generator turns the power on and off when you press **G**.

1. In the Content Browser, right-click and choose **Blueprint Class > Actor**. Name it `BP_Generator` and open it.
2. Click **Class Defaults** in the toolbar. In the Details panel, under **Input**, set **Auto Receive Input** to **Player 0**. This lets the actor hear key presses.
3. In the Event Graph, add the **G** key event. It's under **Input > Keyboard Events** in the right-click menu.
4. From its **Pressed** pin, add a **Flip Flop** node.
5. From **A**, add **Add Fact**, and set its **Tag** to `Power.On`.
6. From **B**, add **Remove Fact**, and set its **Tag** to `Power.On`.
7. Compile, save, and drag a `BP_Generator` into your level.

<!-- IMAGE: the generator's Event Graph. G > Flip Flop > Add Fact / Remove Fact. -->

Add Fact and Remove Fact are under **SimpleCore > World State**. That is all the generator does. It doesn't know what a lamp is.

### 3. Make the lamp

1. Make another Actor Blueprint, name it `BP_Lamp`, and open it.
2. Click **Add** in the Components panel and pick **Sphere**. Rename it `Bulb`. In its Details panel, under **Rendering**, untick **Visible**, so the bulb starts dark.
3. Click **Add** again and pick **Simple Core Observer**.
4. Select the Observer. In its Details panel, click **+** beside **Observed Facts** and set the new entry's tag to `Power.On`. Leave its settings as they are.
5. Still in the Observer's Details panel, scroll to **Events** and click **+** beside **On Fact Added**. In the event it makes, call **Set Visibility** on `Bulb` with **New Visibility** ticked.
6. Wire the event's **Catch Up** pin into a **Print String** node as well, so you can see its value.
7. Click **+** beside **On Fact Removed**, and call **Set Visibility** on `Bulb` with **New Visibility** unticked.
8. Compile, save, and drag a `BP_Lamp` into your level, a little way from the generator.

<!-- IMAGE: the Observer's Details panel with Power.On under Observed Facts. -->
<!-- IMAGE: the lamp's Event Graph. On Fact Added > Set Visibility + Print String; On Fact Removed > Set Visibility. -->

The lamp doesn't know what a generator is either. The two Blueprints share one tag.

### 4. Try it

Press Play, click in the viewport, and press **G**. The bulb appears, and `false` is printed. Press **G** again and the bulb goes dark.

To see the fact, open **Tools > Debug > Facts Panel** and pick **World State**. `Power.On` is listed while the power is on.

<!-- IMAGE: the Facts Panel showing Power.On with a count of 1. -->

### 5. A lamp that arrives late

Now add a way to make a lamp appear in the middle of play. In `BP_Generator`:

1. Add the **L** key event.
2. From **Pressed**, add **Spawn Actor from Class**, and set **Class** to `BP_Lamp`.
3. Add **Get Actor Transform** and wire it into **Spawn Transform**.

Press Play, press **G** to turn the power on, and then press **L**. A new lamp appears where the generator is, and it is already lit. Nothing told it to light: it began watching `Power.On`, and the Observer told it the fact was already true.

This time `true` is printed. That is the **Catch Up** pin. It is false when the fact has just become true, and true when the fact was already true when the lamp began watching. Set state either way, and use the pin to skip things that belong to the moment itself, such as a switch-on sound.

### If something doesn't happen

- **G does nothing.** Click in the viewport first, so the game has the keyboard. Then check that Auto Receive Input is set to Player 0 on `BP_Generator`.
- **The lamp never lights.** Look at the Facts Panel while you press **G**. If `Power.On` appears there, the generator is fine, and the tag under the lamp's Observed Facts is the one to check. If it doesn't appear, check the tag on Add Fact.
- **A node seems to do nothing.** Look in the Output Log for a Warning that starts with `SimpleCore:`. A node called from something that isn't part of the running game says so there, by name.
- **Still stuck.** [Editor tools](EditorTools.md#logging) shows how to log every fact change and every subscription.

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

- [Recipes](Recipes.md): which nodes to use for other things a game needs.
- [Signals](Signals.md): sending events of your own.
- [World state](WorldState.md): more on facts, and how to save them.
- [Troubleshooting](Troubleshooting.md): what to check when something doesn't happen.

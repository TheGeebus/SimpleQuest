# Reacting to Quest Events

*Part of the [SimpleQuest documentation](../README.md#documentation).*

[Objectives](Objectives.md) are how your game *drives* progression. This is how it *listens* - and neither direction requires the framework to hold a reference to your code, or your code to hold one to the framework. Subscriptions route by tag, so a publisher and a listener never need to meet.

Also see the [Diagram: Lifecycle of a Step](StepLifecycleDiagram.md), which shows how the relevant events are related to one another throughout the lifecycle of the Step node.

**Blueprint** — drop the **Observe Quest Lifecycle** async node, feed it a quest tag, and toggle on the lifecycle pins you care about via right-click context menu (Offer Phase: `On Activated`, `On Enabled`, `On Disabled`, `On Give Blocked`, `On Activation Failed`; Run Phase: `On Started`, `On Prerequisite Status Flipped`, `On Progress`, `On Progress Refused`; End Phase: `On Completed`, `On Deactivated`, `On Blocked`, `On Unblocked`). The observation stays bound across the quest's full lifecycle and can receive events for every descendant tag under a parent subscription (e.g. observe on `SimpleQuest.Questline.MyLine` to watch the whole line). Each pin carries the event's `FQuestEventPayload` - `TriggeredActor`, `Instigator`, `NodeInfo`, `CustomData` - plus the event-specific extras (`OutcomeTag` on Completed, `PrereqStatus` on Activated and Prerequisite Status Flipped, `Blockers` on Give Blocked and Progress Refused, `GiverActor` on Started). The proxy subscribes only to events whose pins you've enabled, so unused subscriptions cost nothing. Call `Cancel` on the returned `Observer` reference when you're done, or let the GameInstance tear it down.

**Showing whether something is usable yet.** To light a lever only while its Step's prerequisites are met, wire two pins. `On Activated` carries where they stand to start with, and `On Prerequisite Status Flipped` fires each time they become met or stop being met. Read `bSatisfied` from `PrereqStatus` on both. The pair covers a quest waiting for its Giver, and a Step until it ends. Prerequisites are only half the answer if you also use Set Blocked, because a Blocked Step can't be progressed even with all of them met, so watch `On Blocked` and `On Unblocked` too. For a quest that a Giver hands out, `On Enabled` and `On Disabled` already combine the two: they say whether a give would succeed.

**Completed without Started.** A quest can publish `On Completed` when it never published `On Started`, because [Resolve Quest](BuildingYourFirstProgression.md#completing-a-quest-yourself) can complete a quest before it starts. If `On Activated` opens something in your UI, let `On Completed` close it, whether or not `On Started` came in between.

**One block, several events.** [Blocking a Quest](BuildingYourFirstProgression.md#blocking-a-quest) blocks everything inside it too, so `On Blocked` fires for the Quest and again for each Step and Quest in it, and `On Unblocked` does the same. If you observe a Quest or a whole questline, read `Quest Tag` to see which one each event is about.

**C++** — use the library template for direct handle-based subscriptions:

```c++
#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "Events/QuestStartedEvent.h"

FDelegateHandle Handle = USimpleQuestBlueprintLibrary::SubscribeToQuestEvent<FQuestStartedEvent>(
    this, QuestTag, this, &AMyActor::HandleQuestStarted);

// ... later, to unsubscribe:
USimpleQuestBlueprintLibrary::UnsubscribeFromQuestEvent(this, QuestTag, Handle);
```

This returns a raw `FDelegateHandle`, and you decide how long to keep it. Unlike the Blueprint node, it doesn't catch up: it hears what is published after you subscribe, and nothing about what the quest already did. If your listener can arrive late, ask for the current state when you subscribe, for example with `USimpleQuestBlueprintLibrary::IsQuestLive` and `IsQuestCompleted`. The template guards against stale tags via `IsTagRegisteredInRuntime` and returns an invalid handle if the subsystem or tag can't be resolved.

Components cover the common shapes without either of the above: the Giver, Observer, Trigger, and Reward Recipient components each subscribe on the tags you set on them. The Giver, Observer, and Trigger also handle late registration - an actor that spawns or streams in after an event has fired receives the recorded state on bind. The Reward Recipient doesn't replay anything: a grant reaches the recipients that exist when it is granted, and a recipient that arrives later never sees it.

The Reward Recipient component decides which grants are meant for its actor in **Does Reward Target Me** (`DoesRewardTargetMe` in C++). By default a broadcast grant is meant for every recipient subscribed to its reward type, and a targeted grant for the actor it names and any actor that actor owns, such as a controller's pawn. To change that, subclass the component in C++ or Blueprint and override the function.

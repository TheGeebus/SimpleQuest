// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "BlueprintFunctionLibs/SimpleCoreBlueprintLibrary.h"

#include "Engine/World.h"
#include "Engine/GameInstance.h"
#include "Subsystems/SignalSubsystem.h"
#include "Utilities/SimpleCoreLog.h"


namespace
{
    /**
     * The subsystem a node acts on, or null when there is none to reach, and the node then does nothing. Node is the node's
     * name as a graph shows it, for the log line that says why. Pass null to stay silent, as the two unsubscribe nodes do:
     * they run while things are being torn down, when a missing game is normal.
     */
    template<typename SubsystemType>
    SubsystemType* FindSimpleCoreSubsystem(const UObject* WorldContextObject, const TCHAR* Node)
    {
        const UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
        const UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
        if (SubsystemType* Subsystem = GameInstance ? GameInstance->GetSubsystem<SubsystemType>() : nullptr) return Subsystem;
        if (!Node) return nullptr;

        if (GameInstance)
        {
            UE_LOG(LogSimpleCore, Warning, TEXT("SimpleCore: %s was called while the game instance '%s' has no facts or signals. They are created "
                "after its Init event has run, and are gone once it shuts down. Call %s from Begin Play or later."),
                Node, *GameInstance->GetName(), Node);
        }
        else if (World && !World->IsGameWorld())
        {
            // The level editor, a Construction Script, the widget designer. Not worth a Warning, and a Construction Script can run
            // every frame while its actor is dragged.
            UE_LOG(LogSimpleCore, Verbose, TEXT("SimpleCore: %s was called from '%s', whose world is not a running game, so there are no facts "
                "or signals for it to reach."), Node, *GetPathNameSafe(WorldContextObject));
        }
        else
        {
            UE_LOG(LogSimpleCore, Warning, TEXT("SimpleCore: %s was called from '%s', which is not part of a running game, so there are no facts "
                "or signals for it to reach. Call it from an actor, a component, a widget, or the game instance."),
                Node, *GetPathNameSafe(WorldContextObject));
        }
        return nullptr;
    }
}


// ── Signals ────────────────────────────────────────────────────────────────────────────────────────

void USimpleCoreBlueprintLibrary::PublishMessage(UObject* WorldContextObject, FGameplayTag Channel, const FInstancedStruct& Payload)
{
    if (USignalSubsystem* Signals = FindSimpleCoreSubsystem<USignalSubsystem>(WorldContextObject, TEXT("Publish Message")))
    {
        Signals->PublishRawMessage(Channel, Payload);
    }
}

void USimpleCoreBlueprintLibrary::PublishMessageOnChannels(UObject* WorldContextObject, const TArray<FGameplayTag>& Channels, const FInstancedStruct& Payload, bool bAllChannels)
{
    if (USignalSubsystem* Signals = FindSimpleCoreSubsystem<USignalSubsystem>(WorldContextObject, TEXT("Publish Message On Channels")))
    {
        Signals->PublishMessageOnChannelsRaw(Channels, Payload, bAllChannels);
    }
}

void USimpleCoreBlueprintLibrary::SubscribeMessage(UObject* WorldContextObject, FGameplayTag Channel, const FOnSignalReceived& OnSignalReceived, ESignalRoutingMode Routing)
{
    if (USignalSubsystem* Signals = FindSimpleCoreSubsystem<USignalSubsystem>(WorldContextObject, TEXT("Subscribe Message")))
    {
        Signals->SubscribeMessageDynamic(Channel, OnSignalReceived, Routing);
    }
}

void USimpleCoreBlueprintLibrary::SubscribeMessageOfType(UObject* WorldContextObject, FGameplayTag Channel, UScriptStruct* PayloadType, const FOnSignalReceived& OnSignalReceived, ESignalRoutingMode Routing)
{
    if (USignalSubsystem* Signals = FindSimpleCoreSubsystem<USignalSubsystem>(WorldContextObject, TEXT("Subscribe Message Of Type")))
    {
        Signals->SubscribeMessageOfType(Channel, PayloadType, OnSignalReceived, Routing);
    }
}

void USimpleCoreBlueprintLibrary::UnsubscribeListener(UObject* Listener)
{
    if (USignalSubsystem* Signals = FindSimpleCoreSubsystem<USignalSubsystem>(Listener, nullptr))
    {
        Signals->UnsubscribeListener(Listener);
    }
}

int32 USimpleCoreBlueprintLibrary::UnsubscribeFromChannel(FGameplayTag Channel, UObject* Listener)
{
    if (USignalSubsystem* Signals = FindSimpleCoreSubsystem<USignalSubsystem>(Listener, nullptr))
    {
        return Signals->UnsubscribeFromChannel(Channel, Listener);
    }
    return 0;
}

// ── World State ────────────────────────────────────────────────────────────────────────────────────

void USimpleCoreBlueprintLibrary::AddFact(UObject* WorldContextObject, FGameplayTag Tag, EFactBroadcastMode BroadcastMode)
{
    if (UWorldStateSubsystem* WorldState = FindSimpleCoreSubsystem<UWorldStateSubsystem>(WorldContextObject, TEXT("Add Fact")))
    {
        WorldState->AddFact(Tag, BroadcastMode);
    }
}

void USimpleCoreBlueprintLibrary::RemoveFact(UObject* WorldContextObject, FGameplayTag Tag, EFactBroadcastMode BroadcastMode)
{
    if (UWorldStateSubsystem* WorldState = FindSimpleCoreSubsystem<UWorldStateSubsystem>(WorldContextObject, TEXT("Remove Fact")))
    {
        WorldState->RemoveFact(Tag, BroadcastMode);
    }
}

void USimpleCoreBlueprintLibrary::ClearFact(UObject* WorldContextObject, FGameplayTag Tag, bool bSuppressBroadcast)
{
    if (UWorldStateSubsystem* WorldState = FindSimpleCoreSubsystem<UWorldStateSubsystem>(WorldContextObject, TEXT("Clear Fact")))
    {
        WorldState->ClearFact(Tag, bSuppressBroadcast);
    }
}

void USimpleCoreBlueprintLibrary::ClearAllFacts(UObject* WorldContextObject, bool bSuppressBroadcast)
{
    if (UWorldStateSubsystem* WorldState = FindSimpleCoreSubsystem<UWorldStateSubsystem>(WorldContextObject, TEXT("Clear All Facts")))
    {
        WorldState->ClearAllFacts(bSuppressBroadcast);
    }
}

bool USimpleCoreBlueprintLibrary::HasFact(UObject* WorldContextObject, FGameplayTag Tag)
{
    if (const UWorldStateSubsystem* WorldState = FindSimpleCoreSubsystem<UWorldStateSubsystem>(WorldContextObject, TEXT("Has Fact")))
    {
        return WorldState->HasFact(Tag);
    }
    return false;
}

int32 USimpleCoreBlueprintLibrary::GetFactValue(UObject* WorldContextObject, FGameplayTag Tag)
{
    if (const UWorldStateSubsystem* WorldState = FindSimpleCoreSubsystem<UWorldStateSubsystem>(WorldContextObject, TEXT("Get Fact Value")))
    {
        return WorldState->GetFactValue(Tag);
    }
    return 0;
}

void USimpleCoreBlueprintLibrary::SubscribeToFactAdded(UObject* WorldContextObject, FGameplayTag Channel, const FOnWorldStateFactAdded& OnFactAdded, ESignalRoutingMode Routing)
{
    if (UWorldStateSubsystem* WorldState = FindSimpleCoreSubsystem<UWorldStateSubsystem>(WorldContextObject, TEXT("Subscribe To Fact Added")))
    {
        WorldState->SubscribeToFactAddedDynamic(Channel, OnFactAdded, Routing);
    }
}

void USimpleCoreBlueprintLibrary::SubscribeToFactRemoved(UObject* WorldContextObject, FGameplayTag Channel, const FOnWorldStateFactRemoved& OnFactRemoved, ESignalRoutingMode Routing)
{
    if (UWorldStateSubsystem* WorldState = FindSimpleCoreSubsystem<UWorldStateSubsystem>(WorldContextObject, TEXT("Subscribe To Fact Removed")))
    {
        WorldState->SubscribeToFactRemovedDynamic(Channel, OnFactRemoved, Routing);
    }
}

TMap<FGameplayTag, int32> USimpleCoreBlueprintLibrary::GetAllFacts(UObject* WorldContextObject)
{
    if (const UWorldStateSubsystem* WorldState = FindSimpleCoreSubsystem<UWorldStateSubsystem>(WorldContextObject, TEXT("Get All Facts")))
    {
        return WorldState->GetAllFacts();
    }
    return TMap<FGameplayTag, int32>();
}

void USimpleCoreBlueprintLibrary::RestoreFacts(UObject* WorldContextObject, const TMap<FGameplayTag, int32>& Facts)
{
    if (UWorldStateSubsystem* WorldState = FindSimpleCoreSubsystem<UWorldStateSubsystem>(WorldContextObject, TEXT("Restore Facts")))
    {
        WorldState->RestoreFacts(Facts);
    }
}

void USimpleCoreBlueprintLibrary::AddReadinessHold(UObject* WorldContextObject, FName Holder)
{
    if (UWorldStateSubsystem* WorldState = FindSimpleCoreSubsystem<UWorldStateSubsystem>(WorldContextObject, TEXT("Add Readiness Hold")))
    {
        WorldState->AddReadinessHold(Holder);
    }
}

void USimpleCoreBlueprintLibrary::ReleaseReadinessHold(UObject* WorldContextObject, FName Holder)
{
    if (UWorldStateSubsystem* WorldState = FindSimpleCoreSubsystem<UWorldStateSubsystem>(WorldContextObject, TEXT("Release Readiness Hold")))
    {
        WorldState->ReleaseReadinessHold(Holder);
    }
}

bool USimpleCoreBlueprintLibrary::IsStateReady(UObject* WorldContextObject)
{
    const UWorldStateSubsystem* WorldState = FindSimpleCoreSubsystem<UWorldStateSubsystem>(WorldContextObject, TEXT("Is State Ready"));
    return !WorldState || WorldState->IsStateReady();
}

// ── Gameplay Tags ──────────────────────────────────────────────────────────────────────────────

FGameplayTag USimpleCoreBlueprintLibrary::GetDirectParentTag(FGameplayTag Tag)
{
    return Tag.RequestDirectParent();
}


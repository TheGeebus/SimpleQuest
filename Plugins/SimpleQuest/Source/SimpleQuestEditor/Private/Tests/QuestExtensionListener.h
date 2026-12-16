// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Quests/QuestNodeBase.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "QuestExtensionListener.generated.h"

// A downstream node that relies on the default subscription contract.
UCLASS()
class UQuestExtensionListener final : public UQuestNodeBase
{
    GENERATED_BODY()
public:
    bool ListensForRemoval() const { return UseSymmetricPrereqSubscription(); }
    TFunction<void()> Callback;

    void Receive(FGameplayTag, const FWorldStateFactAddedEvent&) { Callback(); }

    UFUNCTION()
    void ReceiveDynamic(FGameplayTag Channel, FInstancedStruct Payload) { Callback(); }
};

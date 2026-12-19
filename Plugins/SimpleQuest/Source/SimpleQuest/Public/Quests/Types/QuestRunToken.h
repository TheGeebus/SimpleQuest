// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "QuestRunToken.generated.h"

class UQuestlineGraph;
class UQuestManagerSubsystem;
class UQuestNodeBase;

/** A reply identifies one admitted action. It contains no mutable quest data. */
USTRUCT(BlueprintType)
struct SIMPLEQUEST_API FQuestCommandTicket
{
    GENERATED_BODY()
    bool IsValid() const { return Id.IsValid(); }
private:
    friend class UQuestManagerSubsystem;
    UPROPERTY(Transient) FGuid Id;
};

/** The entire synchronous operation, including listeners and nested actions, blocks a partial snapshot. */
class SIMPLEQUEST_API FQuestStateChange
{
public:
	explicit FQuestStateChange(UQuestManagerSubsystem* InManager);
	~FQuestStateChange();
	FQuestStateChange(const FQuestStateChange&) = delete;
	FQuestStateChange& operator=(const FQuestStateChange&) = delete;
private:
	UQuestManagerSubsystem* Manager;
};

/** Lifetime of one registered run in the current session. An unstamped external signal has no run owner. */
USTRUCT()
struct FQuestRunToken
{
    GENERATED_BODY()

    bool HasIssuer() const { return !Issuer.IsExplicitlyNull(); }

private:
    friend class UQuestManagerSubsystem;

    UPROPERTY(Transient)
    TWeakObjectPtr<UQuestlineGraph> Root;

    UPROPERTY(Transient)
    uint64 Run = 0;

    UPROPERTY(Transient)
    uint64 Session = 0;

    UPROPERTY(Transient)
    TWeakObjectPtr<UQuestManagerSubsystem> Issuer;

    // A giver offer or objective may be replaced without restarting the root.
    UPROPERTY(Transient)
    TWeakObjectPtr<UQuestNodeBase> Node;

    UPROPERTY(Transient)
    uint64 Activation = 0;
};

using FQuestDispatchTargets = TArray<TPair<FGameplayTag, FQuestRunToken>>;

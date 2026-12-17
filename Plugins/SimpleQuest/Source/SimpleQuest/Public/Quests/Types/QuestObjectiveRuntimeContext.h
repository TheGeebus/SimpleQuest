// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "QuestObjectiveActivationParams.h"
#include "QuestActivationProvenance.h"
#include "QuestObjectiveRuntimeContext.generated.h"

class AActor;

USTRUCT(BlueprintType)
struct SIMPLEQUEST_API FQuestObjectiveRuntimeContext
{
	GENERATED_BODY()

	/** The caller's raw activation input, verbatim - Instigator, CustomData, lineage, target sets, authored overrides. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, SaveGame)
	FQuestObjectiveActivationParams IncomingParams;

	/** How this activation was initiated. Framework-stamped - read it, never set it. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, SaveGame)
	EQuestActivationProvenance Provenance = EQuestActivationProvenance::Unknown;

	/** The outcome route that drove this activation, if any. Framework-stamped - read it, never set it. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, SaveGame)
	FGameplayTag IncomingOutcomeTag;

	// Return address for this one give attempt. Gameplay Instigator is independent.
	UPROPERTY(Transient) TWeakObjectPtr<AActor> Giver;
	UPROPERTY(Transient) FGuid GiveRequestId;

	// A manager override can redirect a cascade without rewriting its origin history.
	// An explicitly unqualified entry is distinct from a pre-field save.
	UPROPERTY(SaveGame) FName EntrySource;
	UPROPERTY(SaveGame) bool bHasEntrySource = false;

	// A transparent Forward propagates the effective source, even when explicitly
	// cleared. Only pre-field contexts infer it from the original attribution.
	FName GetForwardSource() const
	{
		return bHasEntrySource ? EntrySource : IncomingParams.OriginTag.GetTagName();
	}

	FName GetEntrySource() const
	{
		return Provenance == EQuestActivationProvenance::ChainCascade ? GetForwardSource() : NAME_None;
	}
};
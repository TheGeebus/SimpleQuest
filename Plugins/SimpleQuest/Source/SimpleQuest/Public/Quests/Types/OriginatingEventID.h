// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "OriginatingEventID.generated.h"


/** Identity carried through every route of one quest transition. Older saves use the authored node and quest time. */
USTRUCT(BlueprintType)
struct SIMPLEQUEST_API FOriginatingEventID
{
    GENERATED_BODY()

    /** Authored identity of the originating node - UQuestlineNodeBase::QuestGuid before placement-chain combination. */
    UPROPERTY(BlueprintReadOnly, SaveGame)
    FGuid AuthoredNodeGuid;

    /** Quest time at the originating SetQuestResolved call. Per-tick stable; distinguishes re-firings across ticks. */
    UPROPERTY(BlueprintReadOnly, SaveGame)
    double ResolutionTimestamp = 0.0;

    /** Distinguishes independent transitions in the same frame. Existing saves have an empty value. */
    UPROPERTY(BlueprintReadOnly, SaveGame)
    FGuid CompletionGuid;

    bool operator==(const FOriginatingEventID& Other) const
    {
        if (CompletionGuid.IsValid() || Other.CompletionGuid.IsValid()) return CompletionGuid == Other.CompletionGuid;
        return AuthoredNodeGuid == Other.AuthoredNodeGuid && ResolutionTimestamp == Other.ResolutionTimestamp;
    }

    friend uint32 GetTypeHash(const FOriginatingEventID& Key)
    {
        if (Key.CompletionGuid.IsValid()) return GetTypeHash(Key.CompletionGuid);
        return HashCombine(GetTypeHash(Key.AuthoredNodeGuid), GetTypeHash(Key.ResolutionTimestamp));
    }

    bool IsValid() const { return CompletionGuid.IsValid() || AuthoredNodeGuid.IsValid(); }
};

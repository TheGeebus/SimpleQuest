// SPDX-License-Identifier: MIT
#pragma once

#include "GameFramework/SaveGame.h"
#include "QuestArchiveTestTypes.generated.h"

USTRUCT()
struct FQuestArchiveProbe
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Plain = 0;

	UPROPERTY(SaveGame)
	int32 Flagged = 0;
};

UCLASS()
class UQuestArchiveProbeSave : public USaveGame
{
	GENERATED_BODY()
public:
	UPROPERTY(SaveGame)
	FQuestArchiveProbe Nested;
};

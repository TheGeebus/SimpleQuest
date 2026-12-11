// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Events/QuestRewardGrantedEvent.h"
#include "QuestCompileRewardObserver.generated.h"

UCLASS()
class UQuestCompileRewardObserver : public UObject
{
	GENERATED_BODY()

public:
	FGuid ExpectedReward;
	int32 Grants = 0;

	void OnReward(FGameplayTag, const FQuestRewardGrantedEvent& Event)
	{
		if (Event.Grant.RewardGuid == ExpectedReward) ++Grants;
	}
};

// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "QuestlineNode_PrerequisiteVariadicBase.h"
#include "QuestlineNode_PrerequisiteAnd.generated.h"

UCLASS()
class SIMPLEQUESTEDITOR_API UQuestlineNode_PrerequisiteAnd : public UQuestlineNode_PrerequisiteVariadicBase
{
	GENERATED_BODY()
public:
	virtual void PostLoad() override;
	virtual FText GetNodeTitle(ENodeTitleType::Type TitleType) const override;
};


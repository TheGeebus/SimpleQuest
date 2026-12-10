// SPDX-License-Identifier: MIT
#pragma once

#include "Nodes/QuestlineNode_Step.h"
#include "QuestEditingTestNode.generated.h"

/** Extension node with no editor/menu registration. Its identity must stay unique across a cut. */
UCLASS(Transient, NotBlueprintable, Hidden, HideDropdown)
class UQuestEditingTestNode : public UQuestlineNode_Step
{
	GENERATED_BODY()
public:
	virtual bool CanDuplicateNode() const override { return false; }
};

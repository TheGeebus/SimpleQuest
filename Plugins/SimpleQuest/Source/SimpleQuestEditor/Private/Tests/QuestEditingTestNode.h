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
    TWeakObjectPtr<UObject> ExternalTarget;
    mutable int32 Jumps = 0;
    bool CanJumpToDefinition() const override { return ExternalTarget.IsValid(); }
    UObject* GetJumpTargetForDoubleClick() const override { return ExternalTarget.Get(); }
    void JumpToDefinition() const override { ++Jumps; }

	virtual bool CanDuplicateNode() const override { return false; }
};

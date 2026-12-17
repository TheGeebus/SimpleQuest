// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Nodes/QuestlineNodeBase.h"
#include "QuestlineNode_PrerequisiteBase.generated.h"

struct FToolMenuSection;

UCLASS(Abstract)
class SIMPLEQUESTEDITOR_API UQuestlineNode_PrerequisiteBase : public UQuestlineNodeBase
{
	GENERATED_BODY()
public:
	virtual bool CanUserDeleteNode() const override { return true; }
	virtual bool CanDuplicateNode() const override  { return true; }
	virtual FText GetConditionPinLabel(int32 Index) const;
	virtual FText GetPinDisplayName(const UEdGraphPin* Pin) const override;
	virtual FLinearColor GetNodeTitleColor() const override;
	virtual void GetNodeContextMenuActions(UToolMenu* Menu, UGraphNodeContextMenuContext* Context) const override;

protected:
	/**
	 * The "Prerequisite" section of this node's right-click menu, created on first use. Subclasses add their entries here
	 * instead of adding a section of their own, so the menu shows one "Prerequisite" heading.
	 */
	static FToolMenuSection& FindOrAddPrerequisiteMenuSection(UToolMenu* Menu);
};


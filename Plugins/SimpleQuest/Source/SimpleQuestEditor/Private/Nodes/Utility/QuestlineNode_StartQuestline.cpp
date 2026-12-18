// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Nodes/Utility/QuestlineNode_StartQuestline.h"
#include "Toolkit/QuestlineGraphEditor.h"
#include "Quests/QuestlineGraph.h"

void UQuestlineNode_StartQuestline::JumpToDefinition() const
{
	FQuestlineGraphEditor::OpenNodeDefinition(*this, GetJumpTargetForDoubleClick());
}

UObject* UQuestlineNode_StartQuestline::GetJumpTargetForDoubleClick() const
{
	return Graph.LoadSynchronous();
}

// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Nodes/Utility/QuestlineNode_StartQuestline.h"
#include "Quests/QuestlineGraph.h"

UObject* UQuestlineNode_StartQuestline::GetJumpTargetForDoubleClick() const
{
	return Graph.LoadSynchronous();
}

// SPDX-License-Identifier: MIT
#pragma once

namespace QuestGraphEditingTests
{
	inline void PrepareEntryExport(UEdGraph& Level)
	{
		for (UEdGraphNode* Node : Level.Nodes)
		{
			auto* QuestNode = Cast<UQuestlineNodeBase>(Node);
			if (QuestNode && !QuestNode->QuestGuid.IsValid()) QuestNode->QuestGuid = FGuid::NewGuid();
			if (auto* Content = Cast<UQuestlineNode_ContentBase>(Node))
			{
				Content->DisplayData = nullptr;
				Content->NodeLabel = FText::ChangeKey(TEXT("SimpleQuestTests"), Content->QuestGuid.ToString(), Content->NodeLabel);
			}
			if (auto* Container = Cast<UQuestlineNode_Quest>(Node)) PrepareEntryExport(*Container->GetInnerGraph());
		}
	}
}

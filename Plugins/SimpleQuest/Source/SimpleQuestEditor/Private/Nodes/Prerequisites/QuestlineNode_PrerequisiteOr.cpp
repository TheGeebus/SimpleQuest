// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteOr.h"

FText UQuestlineNode_PrerequisiteOr::GetNodeTitle(ENodeTitleType::Type TitleType) const
{
    return FText::FromString(TEXT("OR"));
}


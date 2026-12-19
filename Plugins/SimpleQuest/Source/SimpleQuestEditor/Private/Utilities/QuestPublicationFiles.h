// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

class UQuestlineGraph;
struct FQuestTagRedirectTransaction;

namespace QuestPublication
{
	// Graph, display and redirect publication must always share a destination.
	FString ConfigDir();
}

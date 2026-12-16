// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

class UQuestlineGraph;
struct FQuestTagRedirectTransaction;

namespace QuestPublication
{
	// Graph, display and redirect publication must always share a destination.
	FString ConfigDir();
	FString RedirectDirectory();
	// Saved reverse writes use the same graph/placement proof as forward publications.
	struct FRedirectDelta
	{
		FName Source;
		FName Expected;
		FName Desired;
	};
	void RecordRedirectOwner(const TSharedPtr<FQuestTagRedirectTransaction>& Transaction, FName Source,
		const UQuestlineGraph& Graph, FGuid Placement);
	void StageUndoWrites(const UQuestlineGraph& Graph);
	void RecoverUndoWrites();
	void ResumeUndoWrite(const FRedirectDelta& Delta, const FString& Receipt, const FSoftObjectPath& Graph, FGuid Placement);
	void StageUndoWrite(const UQuestlineGraph& Graph, FName Anchor, const FRedirectDelta& Delta, FString& Receipt);

#if WITH_DEV_AUTOMATION_TESTS
	TUniqueFunction<void()> IsolateRedirectTransactions();
#endif
}

// SPDX-License-Identifier: MIT
#pragma once

#include "Misc/AutomationTest.h"
#include "Misc/EngineVersionComparison.h"
#include "UObject/ReferenceChainSearch.h"

namespace QuestOperationLifetime
{
	// Collecting an unowned object while production code is about to use it would
	// crash the editor. Check reachability first, then exercise a real collection.
	inline bool Retained(FAutomationTestBase& Test, UObject* Object)
	{
		// A direct strong reference is itself a GC root; it need not have
		// an inbound chain from a different object.
#if UE_VERSION_OLDER_THAN(5, 7, 0)
		if (Object->HasAnyInternalFlags(EInternalObjectFlags::RefCounted)) return true;
#else
		if (Object->GetRefCount() > 0) return true;
#endif
		const FReferenceChainSearch Search(Object, EReferenceChainSearchMode::Shortest);
		return Test.TestTrue(FString::Printf(TEXT("Reachable during notification: %s"), *Object->GetName()),
			!Search.GetReferenceChains().IsEmpty());
	}
}

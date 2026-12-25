// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Signals/Types/SignalRoutingFlags.h"
#include "UObject/Class.h"

namespace
{
	constexpr EAutomationTestFlags RoutingTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Reads a routing value by its saved name, the way a loading asset does. */
	int64 ReadSavedRouting(const TCHAR* SavedName)
	{
		return StaticEnum<ESignalRoutingMode>()->GetValueByNameString(SavedName);
	}
}

// -------------------------------------------------------------------------------------------------
// Ancestors and Bidirectional were offered in the Routing dropdown but never built. Ancestors behaved as
// Exact Match, and Bidirectional as Descendants. An asset saved with either must keep behaving that way,
// which depends on the redirects in DefaultSimpleCore.ini.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalRouting_RemovedValuesLoadAsWhatTheyDid,
	"SimpleCore.Signal.Routing.RemovedValuesLoadAsWhatTheyDid", RoutingTestFlags)
bool FSignalRouting_RemovedValuesLoadAsWhatTheyDid::RunTest(const FString& Parameters)
{
	const int64 ExactMatch = static_cast<int64>(ESignalRoutingMode::ExactMatch);
	const int64 Descendants = static_cast<int64>(ESignalRoutingMode::Descendants);

	TestEqual(TEXT("saved Ancestors"), ReadSavedRouting(TEXT("ESignalRoutingMode::Ancestors")), ExactMatch);
	TestEqual(TEXT("saved Bidirectional"), ReadSavedRouting(TEXT("ESignalRoutingMode::Bidirectional")), Descendants);

	// The two that stay, so a redirect that caught too much would show here.
	TestEqual(TEXT("saved ExactMatch"), ReadSavedRouting(TEXT("ESignalRoutingMode::ExactMatch")), ExactMatch);
	TestEqual(TEXT("saved Descendants"), ReadSavedRouting(TEXT("ESignalRoutingMode::Descendants")), Descendants);
	return true;
}

#endif


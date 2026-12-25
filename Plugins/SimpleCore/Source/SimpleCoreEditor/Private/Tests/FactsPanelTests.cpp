// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Misc/ConfigCacheIni.h"
#include "Widgets/SFactsPanel.h"

namespace
{
	constexpr EAutomationTestFlags FactsPanelTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	void SaveFactsPanelSetting(const TCHAR* Key)
	{
		GConfig->SetString(TEXT("FactsPanel"), Key, TEXT("Saved"), GEditorPerProjectIni);
	}

	bool HasFactsPanelSetting(const TCHAR* Key)
	{
		FString Value;
		return GConfig->GetString(TEXT("FactsPanel"), Key, Value, GEditorPerProjectIni);
	}
}

// -------------------------------------------------------------------------------------------------
// Closing a panel forgets everything saved under its key, including settings from views SimpleCore has
// never heard of, and leaves every other panel's alone. The keys here are ones no real panel uses.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFactsPanel_ClosingClearsOnlyItsOwnSettings,
	"SimpleCore.FactsPanel.ClosingClearsOnlyItsOwnSettings", FactsPanelTestFlags)
bool FFactsPanel_ClosingClearsOnlyItsOwnSettings::RunTest(const FString& Parameters)
{
	SaveFactsPanelSetting(TEXT("ClearTest_1.LastView"));
	SaveFactsPanelSetting(TEXT("ClearTest_1.AnotherPluginsSetting"));
	SaveFactsPanelSetting(TEXT("ClearTest_10.LastView"));

	SFactsPanel::ClearSavedSettings(TEXT("ClearTest_1"));

	TestFalse(TEXT("the closed panel's view is still saved"), HasFactsPanelSetting(TEXT("ClearTest_1.LastView")));
	TestFalse(TEXT("another plugin's setting for that panel is still saved"), HasFactsPanelSetting(TEXT("ClearTest_1.AnotherPluginsSetting")));
	TestTrue(TEXT("panel 10's view is still saved after closing panel 1"), HasFactsPanelSetting(TEXT("ClearTest_10.LastView")));

	SFactsPanel::ClearSavedSettings(TEXT("ClearTest_10"));   // leave nothing behind in the user's settings
	return true;
}

#endif


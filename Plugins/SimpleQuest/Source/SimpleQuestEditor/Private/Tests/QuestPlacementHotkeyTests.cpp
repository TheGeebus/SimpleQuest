// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "GenericPlatform/GenericApplication.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Misc/AutomationTest.h"
#include "Toolkit/QuestlineGraphPanel.h"

namespace QuestPlacementHotkeyTest
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** A key press as Slate delivers it, with the given modifiers held (left-hand keys; either side counts) */
	FKeyEvent Press(const FKey Key, const bool bShift = false, const bool bControl = false, const bool bAlt = false, const bool bCapsLock = false)
	{
		const FModifierKeysState Modifiers(bShift, false, bControl, false, bAlt, false, false, false, bCapsLock);
		return FKeyEvent(Key, Modifiers, 0u, false, 0u, 0u);
	}
}

/**
 * Placement hotkeys count only on their own. With a modifier held, the same letters are editor commands: Shift+W/A/S/D align,
 * Ctrl+A selects all, Ctrl+S saves, Ctrl+D duplicates. Each failure message reads "Expected '<claim>' to be true/false".
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPlacementHotkey_ModifiedKeys, "SimpleQuest.Hotkey.PlacementIgnoresModifiedKeys", QuestPlacementHotkeyTest::Flags)
bool FQuestPlacementHotkey_ModifiedKeys::RunTest(const FString& Parameters)
{
	using namespace QuestPlacementHotkeyTest;

	for (const FKey& Key : { EKeys::Q, EKeys::W, EKeys::E, EKeys::R, EKeys::X, EKeys::A, EKeys::S, EKeys::D })
	{
		TestTrue(*FString::Printf(TEXT("%s on its own is a placement key"), *Key.ToString()), SQuestlineGraphPanel::IsPlacementHotkey(Press(Key)));
	}

	TestFalse(TEXT("Shift+W is a placement key"), SQuestlineGraphPanel::IsPlacementHotkey(Press(EKeys::W, true)));
	TestFalse(TEXT("Shift+A is a placement key"), SQuestlineGraphPanel::IsPlacementHotkey(Press(EKeys::A, true)));
	TestFalse(TEXT("Alt+Shift+S is a placement key"), SQuestlineGraphPanel::IsPlacementHotkey(Press(EKeys::S, true, false, true)));
	TestFalse(TEXT("Ctrl+A is a placement key"), SQuestlineGraphPanel::IsPlacementHotkey(Press(EKeys::A, false, true)));
	TestFalse(TEXT("Ctrl+S is a placement key"), SQuestlineGraphPanel::IsPlacementHotkey(Press(EKeys::S, false, true)));
	TestFalse(TEXT("Ctrl+D is a placement key"), SQuestlineGraphPanel::IsPlacementHotkey(Press(EKeys::D, false, true)));
	TestFalse(TEXT("F is a placement key"), SQuestlineGraphPanel::IsPlacementHotkey(Press(EKeys::F)));
	TestTrue(TEXT("A with Caps Lock on is a placement key"), SQuestlineGraphPanel::IsPlacementHotkey(Press(EKeys::A, false, false, false, true)));
	return true;
}

#endif


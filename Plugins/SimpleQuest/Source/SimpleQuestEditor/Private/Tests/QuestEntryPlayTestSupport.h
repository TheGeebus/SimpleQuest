// SPDX-License-Identifier: MIT
#pragma once

namespace QuestGraphEditingTests
{
	using QuestTestFixtures::CompleteInstance;

	inline bool WithEntryTestWorld(FAutomationTestBase& Test, TFunctionRef<bool(UGameInstance&, UWorld&)> Run)
	{
		const QuestTestFixtures::FQuestWorld Game;
		UWorld* World = Game.World;
		if (!Test.TestNotNull(TEXT("A fresh standalone world"), World)) return false;
		return Run(*Game.Instance, *World);
	}

}

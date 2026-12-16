// SPDX-License-Identifier: MIT
#pragma once

namespace QuestGraphEditingTests
{
	using QuestTestFixtures::FCompileFixture;
	using QuestTestFixtures::FGraphFixture;
	constexpr auto Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	inline FString NewPackageName()
	{
		return TEXT("/Temp/Automation/SimpleQuest/") + FGuid::NewGuid().ToString() + TEXT("/QL_CompileFixture");
	}

	template <typename T>
	inline T* AddNode(UEdGraph& Graph)
	{
		FGraphNodeCreator<T> Creator(Graph);
		T* Node = Creator.CreateNode();
		Creator.Finalize();
		return Node;
	}

}

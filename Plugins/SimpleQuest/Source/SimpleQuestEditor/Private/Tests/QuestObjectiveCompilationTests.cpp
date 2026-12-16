// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Logging/TokenizedMessage.h"
#include "Misc/AutomationTest.h"
#include "Tests/QuestGraphFixture.h"
#include "Utilities/QuestlineGraphCompiler.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestMissingObjective, "SimpleQuest.GraphEditor.ObjectiveReference.MissingClassFailsCompile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FQuestMissingObjective::RunTest(const FString&)
{
	for (const bool bPreviouslyCompiled : {false, true})
	{
		const FString ID = TEXT("MissingObjective") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/Automation/SimpleQuest/") + ID));
		if (!TestTrue(TEXT("Compile fixture exists"), Fixture.IsValid())) return false;
		TArray<UQuestlineNode_Step*> Steps;
		Fixture.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
		if (!TestEqual(TEXT("Fixture has two steps"), Steps.Num(), 2)) return false;

		FQuestlineGraphCompiler Compiler;
		if (bPreviouslyCompiled)
		{
			Fixture.Graph->SetQuestlineID(ID + TEXT("Original"));
			if (!TestTrue(TEXT("Publish a valid graph first"), Compiler.Compile(Fixture.Graph))) return false;
		}
		const auto Nodes = Fixture.Graph->GetCompiledNodes();
		const auto Tags = Fixture.Graph->GetCompiledQuestTags();
		if (!TestEqual(TEXT("Initial published step count"), Nodes.Num(), bPreviouslyCompiled ? 2 : 0)) return false;
		if (!TestTrue(TEXT("Tags exist only for a published graph"), Tags.IsEmpty() == !bPreviouslyCompiled)) return false;

		// Use a different identity so even a temporary registration of the rejected graph is observable.
		Fixture.Graph->SetQuestlineID(ID);
		const FName Candidate(TEXT("SimpleQuest.Questline.") + ID);
		TestFalse(TEXT("The candidate has no registered tag yet"), FGameplayTag::RequestGameplayTag(Candidate, false).IsValid());
		const TCHAR* Missing = TEXT("/Game/SimpleQuestAutomation/MissingObjective.MissingObjective_C");
		Steps[0]->ObjectiveClass = TSoftClassPtr<UQuestObjective>(FSoftObjectPath(Missing));
		AddExpectedError(TEXT("cannot use Objective Class"), EAutomationExpectedErrorFlags::Contains, 1);
		TestFalse(TEXT("A missing class fails compilation"), Compiler.Compile(Fixture.Graph));
		TestTrue(TEXT("Diagnostic names the affected step and missing class"), Compiler.GetMessages().ContainsByPredicate(
			[Missing](const TSharedRef<FTokenizedMessage>& Message)
			{
				const FString Text = Message->ToText().ToString();
				return Message->GetSeverity() == EMessageSeverity::Error && Text.Contains(TEXT("First")) && Text.Contains(Missing);
			}));
		TestFalse(TEXT("The rejected identity was not registered"), FGameplayTag::RequestGameplayTag(Candidate, false).IsValid());
		TestEqual(TEXT("Failed compile preserves all published tags"), Fixture.Graph->GetCompiledQuestTags(), Tags);
		TestEqual(TEXT("Failed compile preserves the published step count"), Fixture.Graph->GetCompiledNodes().Num(), Nodes.Num());
		for (const auto& [Tag, Node] : Nodes)
		{
			TestTrue(TEXT("Failed compile preserves each published object"), Fixture.Graph->GetCompiledNodes().FindRef(Tag) == Node);
		}
	}
	return true;
}

#endif

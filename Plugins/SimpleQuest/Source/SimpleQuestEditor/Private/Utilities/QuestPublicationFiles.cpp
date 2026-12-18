// SPDX-License-Identifier: MIT
#include "Utilities/QuestPublicationFiles.h"
#include "SimpleQuestEditor.h"
#include "Misc/Paths.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "GameplayTagsManager.h"
#include "GameplayTagsSettings.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#endif

namespace QuestPublication
{
#if WITH_DEV_AUTOMATION_TESTS
	static FString TestRoot;
#endif

	FString ConfigDir()
	{
#if WITH_DEV_AUTOMATION_TESTS
		if (!TestRoot.IsEmpty()) return TestRoot / TEXT("Config");
#endif
		return FPaths::ProjectConfigDir();
	}

	FString RedirectDirectory()
	{
#if WITH_DEV_AUTOMATION_TESTS
		if (!TestRoot.IsEmpty()) return TestRoot / TEXT("Redirects");
#endif
		return FPaths::ProjectSavedDir() / TEXT("SimpleQuest/Redirects");
	}
}

#if WITH_DEV_AUTOMATION_TESTS
// A fixture owns its files from before RunTest through the last latent command.
// Restoring project files on exit would lose external edits and cannot survive a crash.
void FSimpleQuestEditor::BeginPublicationTest(FAutomationTestBase* Test)
{
	if (!Test || !Test->GetBeautifiedTestName().StartsWith(TEXT("SimpleQuest."))) return;
	check(!RestorePublication);
	QuestPublication::TestRoot = FPaths::ProjectSavedDir() / TEXT("Automation/QuestPublication") / FGuid::NewGuid().ToString();
	auto& Files = IFileManager::Get();
	const FString Config = QuestPublication::ConfigDir();
	Files.MakeDirectory(*(Config / TEXT("SimpleQuest")), true);
	for (const TCHAR* Name : { TEXT("SimpleQuest/SimpleQuestCompiledTags.ini"),
		TEXT("SimpleQuest/SimpleQuestCompiledDisplay.ini"), TEXT("DefaultGameplayTags.ini") })
	{
		const FString From = FPaths::ProjectConfigDir() / Name;
		if (Files.FileExists(*From) && Files.Copy(*(Config / Name), *From) != COPY_OK)
		{
			Test->AddError(FString::Printf(TEXT("Cannot prepare test configuration from %s"), *From));
		}
	}

	RestorePublication = [this, Registry = CompiledTagRegistry, Staged = UnpublishedTagsByPackage,
		Names = CompiledNativeTagNames,
		Redirects = GetDefault<UGameplayTagsSettings>()->GameplayTagRedirects,
		Transactions = QuestPublication::IsolateRedirectTransactions(),
		Unsaved = MoveTemp(UnsavedTagRenames), Pending = MoveTemp(PendingRedirectWrites),
		Compilations = MoveTemp(SavedQuestCompilations), Displays = MoveTemp(PendingDisplaySections)]() mutable
	{
		Transactions();
		PendingRedirectWrites = MoveTemp(Pending);
		UnsavedTagRenames = MoveTemp(Unsaved);
		SavedQuestCompilations = MoveTemp(Compilations);
		PendingDisplaySections = MoveTemp(Displays);
		auto& Live = GetMutableDefault<UGameplayTagsSettings>()->GameplayTagRedirects;
		const auto Added = CompiledNativeTagNames.Difference(Names);
		const auto Removed = Names.Difference(CompiledNativeTagNames);
		const bool bRefresh = Live != Redirects || !Removed.IsEmpty();
		CompiledTagRegistry = MoveTemp(Registry);
		UnpublishedTagsByPackage = MoveTemp(Staged);
		Live = MoveTemp(Redirects);
		// Do not unregister and re-register the adopter's entire native tag tree per test.
		if (!Removed.IsEmpty()) AddNativeTagsForGraph(Removed.Array());
		if (!Added.IsEmpty()) RemoveNativeTagsForGraph(Added.Array());
		else if (bRefresh) UGameplayTagsManager::Get().EditorRefreshGameplayTagTree();
	};
}

void FSimpleQuestEditor::EndPublicationTest(FAutomationTestBase*)
{
	if (!RestorePublication) return;
	RestorePublication();
	RestorePublication = nullptr;
	IFileManager::Get().DeleteDirectory(*QuestPublication::TestRoot, false, true);
	QuestPublication::TestRoot.Reset();
}
#endif

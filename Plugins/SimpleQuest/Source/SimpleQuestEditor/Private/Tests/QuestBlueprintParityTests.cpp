// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraphSchema_K2.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Objectives/QuestObjective.h"
#include "Quests/Quest.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/QuestStep.h"
#include "UObject/Class.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"

namespace QuestBlueprintParityTest
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Classes from the two runtime modules adopters extend, SimpleCore and SimpleQuest (not their editor modules) */
	bool IsFrameworkRuntimeClass(const UClass* Class)
	{
		const FString Path = Class->GetPathName();
		return Path.StartsWith(TEXT("/Script/SimpleCore.")) || Path.StartsWith(TEXT("/Script/SimpleQuest."));
	}

	/** The first Blueprint event (BlueprintImplementableEvent or BlueprintNativeEvent) the class itself declares, if any */
	const UFunction* FindOwnBlueprintEvent(const UClass* Class)
	{
		for (TFieldIterator<UFunction> It(Class, EFieldIteratorFlags::ExcludeSuper); It; ++It)
		{
			if (It->HasAnyFunctionFlags(FUNC_BlueprintEvent)) return *It;
		}
		return nullptr;
	}
}

/**
 * A Blueprint event is an override point, and Blueprint can only override one from a Blueprint subclass. So every
 * framework class that declares a Blueprint event must be a class a Blueprint can derive from; otherwise only C++ can
 * override the event. Interfaces are left out: a Blueprint implements those rather than deriving from them. Each failure
 * message reads "Expected '<claim>' to be true".
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestBlueprintParity_EventsHaveABlueprintParent, "SimpleQuest.Parity.BlueprintEventsCanBeOverriddenInBlueprint", QuestBlueprintParityTest::Flags)
bool FQuestBlueprintParity_EventsHaveABlueprintParent::RunTest(const FString& Parameters)
{
	using namespace QuestBlueprintParityTest;

	int32 ClassesChecked = 0;
	bool bReachedObjective = false;
	for (TObjectIterator<UClass> It; It; ++It)
	{
		const UClass* Class = *It;
		if (!Class->HasAnyClassFlags(CLASS_Native) || Class->HasAnyClassFlags(CLASS_Interface | CLASS_Deprecated | CLASS_NewerVersionExists)) continue;
		if (!IsFrameworkRuntimeClass(Class)) continue;

		const UFunction* Event = FindOwnBlueprintEvent(Class);
		if (!Event) continue;

		++ClassesChecked;
		bReachedObjective |= Class == UQuestObjective::StaticClass();
		TestTrue(*FString::Printf(TEXT("%s, which declares the Blueprint event %s, can be a Blueprint parent"), *Class->GetName(), *Event->GetName()),
			FKismetEditorUtilities::CanCreateBlueprintOfClass(Class));
	}

	// Guards against a green that checked nothing: UQuestObjective declares Blueprint events, so the scan must reach it
	TestTrue(TEXT("the scan reached UQuestObjective's Blueprint events"), bReachedObjective);
	AddInfo(FString::Printf(TEXT("Checked %d framework classes that declare Blueprint events"), ClassesChecked));
	return true;
}

/**
 * The questline compiler makes every quest node, and a node class declares nothing a Blueprint can override, so a Blueprint has no
 * use for one as a parent, a variable type, or a cast target. A class inherits all three from the Blueprintable specifier on any
 * parent, so one specifier on a node class opens every class under it. This asks the editor about each node class in turn.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestBlueprintParity_NodeClassesStayOutOfBlueprint, "SimpleQuest.Parity.QuestNodeClassesAreNotOfferedToBlueprint", QuestBlueprintParityTest::Flags)
bool FQuestBlueprintParity_NodeClassesStayOutOfBlueprint::RunTest(const FString& Parameters)
{
	bool bReachedBase = false;
	bool bReachedQuest = false;
	bool bReachedStep = false;
	for (TObjectIterator<UClass> It; It; ++It)
	{
		const UClass* Class = *It;
		if (!Class->HasAnyClassFlags(CLASS_Native) || !Class->IsChildOf(UQuestNodeBase::StaticClass())) continue;

		bReachedBase |= Class == UQuestNodeBase::StaticClass();
		bReachedQuest |= Class == UQuest::StaticClass();
		bReachedStep |= Class == UQuestStep::StaticClass();
		TestTrue(*FString::Printf(TEXT("%s is not offered as a Blueprint parent"), *Class->GetName()),
			!FKismetEditorUtilities::CanCreateBlueprintOfClass(Class));
		TestTrue(*FString::Printf(TEXT("%s is not offered as a Blueprint variable type or cast target"), *Class->GetName()),
			!UEdGraphSchema_K2::IsAllowableBlueprintVariableType(Class));
	}

	// Guards against a green that checked nothing: the scan must reach the base class, Quest, and Quest Step
	TestTrue(TEXT("the scan reached UQuestNodeBase, UQuest, and UQuestStep"), bReachedBase && bReachedQuest && bReachedStep);
	return true;
}

#endif


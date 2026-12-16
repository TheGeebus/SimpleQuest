// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Objectives/QuestObjective.h"
#include "Quests/QuestlineGraph.h"
#include "UObject/StructOnScope.h"

namespace QuestTestFixtures
{
	inline FGameplayTag StepTag(const UQuestlineGraph& Graph, const TCHAR* Label)
	{
		return FGameplayTag::RequestGameplayTag(
			FName(Graph.GetCompiledIdentityTag().ToString() + TEXT(".") + Label), false);
	}

	struct FQuestWorld
	{
		TStrongObjectPtr<UGameInstance> Instance{NewObject<UGameInstance>(GEngine)};
		UWorld* World;

		FQuestWorld()
		{
			Instance->InitializeStandalone();
			World = Instance->GetWorld();
		}

		~FQuestWorld()
		{
			if (!World) return;
			Instance->Shutdown();
			GEngine->DestroyWorldContext(World);
			World->DestroyWorld(false);
		}

		bool IsActive(const UQuestlineGraph& Graph, const TCHAR* Label) const
		{
			return USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(World, StepTag(Graph, Label)) != nullptr;
		}
	};

	inline bool CompleteInstance(UQuestObjective* Objective, FGameplayTag Solved, AActor* Instigator = nullptr)
	{
		auto* Function = Objective ? Objective->FindFunction(TEXT("CompleteObjectiveWithOutcome")) : nullptr;
		const auto* Field = Function ? FindFProperty<FStructProperty>(Function, TEXT("OutcomeTag")) : nullptr;
		if (!Field) return false;
		FStructOnScope Arguments(Function);
		*Field->ContainerPtrToValuePtr<FGameplayTag>(Arguments.GetStructMemory()) = Solved;
		if (Instigator)
		{
			const auto* Forward = FindFProperty<FStructProperty>(Function, TEXT("InForwardParams"));
			if (!Forward) return false;
			Forward->ContainerPtrToValuePtr<FQuestObjectiveActivationParams>(Arguments.GetStructMemory())->Instigator = Instigator;
		}
		Objective->ProcessEvent(Function, Arguments.GetStructMemory());
		return true;
	}
}

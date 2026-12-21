// SPDX-License-Identifier: MIT
#pragma once

namespace QuestCompilePublicationTests
{
	inline bool IsStepActive(UQuestlineGraph& Graph, const TCHAR* Expected, const TCHAR* Other)
	{
		const FQuestWorld Game;
		if (!Game.World) return false;
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, &Graph);
		return Game.IsActive(Graph, Expected) && !Game.IsActive(Graph, Other);
	}

	inline bool CheckReplay(FAutomationTestBase& Test, UQuestlineGraph& Graph, const TCHAR* Label, bool bCanReplay)
	{
		const FQuestWorld Game;
		if (!Test.TestNotNull(TEXT("Start a game world"), Game.World)) return false;
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, &Graph);
		const bool bStarted = Test.TestTrue(TEXT("The published step starts in a new world"), Game.IsActive(Graph, Label));
		USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, &Graph);
		const bool bEnded = Test.TestFalse(TEXT("End Questline releases the active Objective"), Game.IsActive(Graph, Label));
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, &Graph);
		return Test.TestEqual(TEXT("Restart follows the last successful compile"), Game.IsActive(Graph, Label), bCanReplay)
			&& bStarted && bEnded;
	}

	inline bool SaveThroughEditor(UAssetEditorSubsystem& Editors, UQuestlineGraph& Graph)
	{
		IAssetEditorInstance* Instance = Editors.FindEditorForAsset(&Graph, false);
		const auto Save = FInputBindingManager::Get().FindCommandInContext(TEXT("AssetEditor"), TEXT("SaveAsset"));
		TGuardValue<bool> ScriptSave(GIsRunningUnattendedScript, true);
		return Instance && Save && static_cast<FQuestlineGraphEditor*>(Instance)->GetToolkitCommands()->TryExecuteAction(Save.ToSharedRef());
	}
}


namespace QuestCompilePublicationTests
{
	inline FGuid AddXP(UQuestlineGraph& Graph, FGameplayTag Outcome, int32 Amount)
	{
		auto* Reward = NewObject<UXPReward>(&Graph);
		Reward->RewardGuid = FGuid::NewGuid();
		FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(Reward, Amount);
		Graph.QuestlineRewards.FindOrAdd(Outcome).Rewards.Add(Reward);
		return Reward->RewardGuid;
	}

	inline bool Complete(const FQuestWorld& Game, const UQuestlineGraph& Graph, const TCHAR* Label, FGameplayTag Solved, AActor* Instigator = nullptr)
	{
		auto* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, StepTag(Graph, Label));
		return CompleteInstance(Objective, Solved, Instigator);
	}

	inline void ObserveXP(const FQuestWorld& Game, UQuestCompileRewardObserver& Observer, FGuid Reward)
	{
		Observer.ExpectedReward = Reward;
		Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(
			FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Reward.Experience")),
			&Observer, &UQuestCompileRewardObserver::OnReward);
	}

	inline void AppendModifier(UQuestRewardBase& Reward, UQuestRewardModifier& Modifier)
	{
		const auto* Property = FindFProperty<FArrayProperty>(Reward.GetClass(), TEXT("Modifiers"));
		FScriptArrayHelper Array(Property, Property->ContainerPtrToValuePtr<void>(&Reward));
		CastFieldChecked<FObjectProperty>(Property->Inner)->SetObjectPropertyValue(Array.GetRawPtr(Array.AddValue()), &Modifier);
	}
}

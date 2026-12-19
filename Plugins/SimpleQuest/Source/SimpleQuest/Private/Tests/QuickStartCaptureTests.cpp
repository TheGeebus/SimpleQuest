// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuickStartCaptureProbe.h"
#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "Demo/QuickStartSaveGame.h"
#include "Demo/QuickStartSaveSubsystem.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Subsystems/WorldStateSubsystem.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestQuickStartCapture, "SimpleQuest.Runtime.Contract.QuickStartCommit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FQuestQuickStartCapture::RunTest(const FString&)
{
	using API = USimpleQuestBlueprintLibrary;
	TStrongObjectPtr<UGameInstance> Game(NewObject<UGameInstance>(GEngine));
	Game->InitializeStandalone();
	auto* World = Game->GetWorld();
	ON_SCOPE_EXIT { Game->Shutdown(); GEngine->DestroyWorldContext(World); World->DestroyWorld(false); };
	auto* Service = Game->GetSubsystem<UQuickStartSaveSubsystem>();
	auto* Facts = Game->GetSubsystem<UWorldStateSubsystem>();
	TStrongObjectPtr<UQuickStartCaptureProbe> Target(NewObject<UQuickStartCaptureProbe>(Game.Get()));
	TScriptInterface<IQuickStartSaveTarget> Participant;
	Participant.SetObject(Target.Get());
	Participant.SetInterface(Cast<IQuickStartSaveTarget>(Target.Get()));
	if (!Service || !Facts) return false;
	Service->RegisterSaveTarget(Participant); // Fresh game, no data pending.
	const auto Fact = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const auto Read = [](const FString& Path)
	{
		TArray<uint8> Bytes;
		UGameplayStatics::LoadDataFromSlot(Bytes, Path, 0);
		return Bytes;
	};

	enum class EAction { Reject, Replace, Mutate, Hold, Missing };
	for (auto Action : {EAction::Reject, EAction::Replace, EAction::Mutate, EAction::Hold, EAction::Missing})
	{
		const auto Slot = TEXT("Capture_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const auto Path = Slot + TEXT(".v2");
		const auto Other = Slot + TEXT("_Other");
		if (UGameplayStatics::DoesSaveGameExist(Path, 0) || UGameplayStatics::DoesSaveGameExist(Other + TEXT(".v2"), 0)) return false;
		ON_SCOPE_EXIT {
			for (auto& File : {Path, Other + TEXT(".v2")})
				if (UGameplayStatics::DoesSaveGameExist(File, 0)) UGameplayStatics::DeleteGameInSlot(File, 0);
		};
		auto* Original = CastChecked<UQuickStartSaveGame>(UGameplayStatics::CreateSaveGameObject(UQuickStartSaveGame::StaticClass()));
		if (API::TryCaptureWithoutAdvancing(Game.Get(), Original->Snapshot) != EQuestSnapshotCaptureResult::Captured) return false;
		Original->LogicalSlot = Slot;
		Original->GoldTotal = 333;
		if (Action == EAction::Reject)
			Original->Snapshot.ObjectiveStates.Add(FGuid::NewGuid()).bHasState = false;
		if (!UGameplayStatics::SaveGameToSlot(Original, Path, 0)) return false;
		const auto Before = Read(Path);
		if (Before.IsEmpty()) return false;
		FQuestAdvancementHold Hold;
		int32 Visits = 0;
		Target->DuringCapture = [&](UQuickStartSaveGame* Payload)
		{
			++Visits;
			Payload->GoldTotal = 149;
			switch (Action)
			{
			case EAction::Reject: Service->RequestLoad(Slot); break;
			case EAction::Replace: API::ResetQuestState(Game.Get()); break;
			case EAction::Mutate: Facts->AddFact(Fact); break;
			case EAction::Hold: Hold = API::HoldQuestAdvancement(Game.Get(), Fact, TEXT("During capture")); break;
			case EAction::Missing: Service->RequestLoad(Other); break;
			}
		};
		Service->RequestSave(Slot);
		Target->DuringCapture = {};
		TestEqual(TEXT("Participant was called once"), Visits, 1);
		if (Action == EAction::Missing)
			TestTrue(TEXT("Adapter-only refusal does not revoke the session"), Read(Path) != Before);
		else
			TestTrue(TEXT("A revoked attempt preserves the original bytes"), Read(Path) == Before);
		if (Action == EAction::Reject)
		{
			Service->RequestSave(Slot);
			TestTrue(TEXT("Retried save still protects the file"), Read(Path) == Before);
			Service->RequestSave(Other);
			TestFalse(TEXT("Rejection also protects a fresh destination"), UGameplayStatics::DoesSaveGameExist(Other + TEXT(".v2"), 0));
		}
		if (Action == EAction::Hold)
		{
			TestTrue(TEXT("Capture did not advance a hold"), API::HasActiveNarrativeHold(Game.Get()));
			API::ReleaseQuestAdvancement(Game.Get(), Hold);
		}
		API::ResetQuestState(Game.Get());
		Service->RequestSave(Other);
		TestTrue(TEXT("A new attempt works after reset"), Service->HasSave(Other));
	}
	return !HasAnyErrors();
}

#endif

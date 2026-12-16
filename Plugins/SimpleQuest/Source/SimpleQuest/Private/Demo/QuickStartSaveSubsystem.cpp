// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "QuickStartSaveSubsystem.h"

#include "Engine/World.h"
#include "UObject/StrongObjectPtr.h"
#include "TimerManager.h"
#include "Kismet/GameplayStatics.h"
#include "QuickStartSaveGame.h"
#include "SimpleQuestLog.h"
#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/QuestManagerSubsystem.h"

namespace
{
	// v1 wrote literal names. v2 and v3 append one suffix, even if the name already ends
	// in .v2. Never remove a suffix from an unversioned user's logical name.
	struct FQuickStartSlot
	{
		FString Destination;
		TStrongObjectPtr<UQuickStartSaveGame> Read;
		bool bCanWrite = false;
	};

	FQuickStartSlot ResolveSlot(const FString& Name)
	{
		FQuickStartSlot Slot;
		if (Name.IsEmpty()) return Slot;
		Slot.Destination = Name + TEXT(".v2");
		for (const FString& Path : {Slot.Destination, Name})
		{
			const bool AtDestination = Path == Slot.Destination;
			if (!UGameplayStatics::DoesSaveGameExist(Path, 0))
			{
				if (AtDestination) Slot.bCanWrite = true;
				continue;
			}
			TArray<uint8> Bytes;
			if (!UGameplayStatics::LoadDataFromSlot(Bytes, Path, 0) || Bytes.Num() < 8) return Slot;
			auto* File = Cast<UQuickStartSaveGame>(UGameplayStatics::LoadGameFromMemory(Bytes));
			if (!File || !File->WasReadCompletely() || !FSimpleQuestSaveSnapshot::SupportsVersion(File->Snapshot.Version)) return Slot;
			FString Owner = Path;
			if (File->Snapshot.Version >= 2 && !Owner.RemoveFromEnd(TEXT(".v2"), ESearchCase::CaseSensitive)) return Slot;
			if (Owner.IsEmpty() || (!File->LogicalSlot.IsEmpty() && !File->LogicalSlot.Equals(Owner, ESearchCase::CaseSensitive))) return Slot;
			if (!Name.Equals(Owner, ESearchCase::CaseSensitive)) continue;
			Slot.Read.Reset(File);
			if (AtDestination) Slot.bCanWrite = File->Snapshot.Version == FSimpleQuestSaveSnapshot::CurrentVersion;
			break;
		}
		return Slot;
	}
}

void UQuickStartSaveSubsystem::ForEachLiveTarget(TFunctionRef<void(UObject&)> Visit)
{
	for (int32 Index = SaveTargets.Num() - 1; Index >= 0; --Index)
	{
		if (UObject* Target = SaveTargets[Index].Get())
		{
			Visit(*Target);
		}
		else
		{
			SaveTargets.RemoveAtSwap(Index);   // destroyed between registration and now; nothing to persist
		}
	}
}

void UQuickStartSaveSubsystem::RequestSave(const FString& SlotName)
{
	if (const auto* State = GetGameInstance()->GetSubsystem<UQuestStateSubsystem>())
	{
		SaveForSession(SlotName, State->GetSessionGeneration());
	}
}

void UQuickStartSaveSubsystem::SaveForSession(const FString& SlotName, uint64 Generation)
{
	const auto* State = GetGameInstance()->GetSubsystem<UQuestStateSubsystem>();
	if (!State || State->GetSessionGeneration() != Generation) return;

	auto* Manager = GetGameInstance()->GetSubsystem<UQuestManagerSubsystem>();
	if (!Manager) return;
	TArray<uint8> Image;
	FString Destination;
	bool bSlotRefused = false;
	FName Level;
	const auto Result = Manager->TryPrepareSave([&](FSimpleQuestSaveSnapshot&& Snapshot)
	{
		TStrongObjectPtr<UQuickStartSaveGame> Save(Cast<UQuickStartSaveGame>(
			UGameplayStatics::CreateSaveGameObject(UQuickStartSaveGame::StaticClass())));
		if (!Save.IsValid()) return false;
		Level = FName(*UGameplayStatics::GetCurrentLevelName(GetGameInstance(), true));
		Save->Snapshot = MoveTemp(Snapshot);
		Save->LevelName = Level;
		ForEachLiveTarget([&](UObject& Target)
		{
			IQuickStartSaveTarget::Execute_CaptureSaveData(&Target, Save.Get());
		});

		Save->LogicalSlot = SlotName;
		if (!UGameplayStatics::SaveGameToMemory(Save.Get(), Image)) return false;
		const auto Slot = ResolveSlot(SlotName);
		if (!Slot.bCanWrite)
		{
			bSlotRefused = true;
			UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Refusing to overwrite incompatible or occupied slot '%s'. Choose another name."), *Slot.Destination);
			return false;
		}
		Destination = Slot.Destination;
		return true;
	});
	if (bSlotRefused) return;
	if (Result == EQuestSnapshotCaptureResult::Busy && Image.IsEmpty())
	{
		// Only an in-flight game operation is retried automatically. A held narrative waits for another request.
		if (USimpleQuestBlueprintLibrary::HasActiveNarrativeHold(GetGameInstance()))
		{
			UE_LOG(LogSimpleQuestActivation, Log, TEXT("Save deferred by a narrative hold. Request it again after release."));
			return;
		}
		// The game instance timer survives a level change. A save requested during a load waits for its graph batch.
		GetGameInstance()->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this,
			[this, SlotName, Generation] { SaveForSession(SlotName, Generation); }));
		return;
	}
	// A target may have changed the world, requested a rejected load, or
	// acquired a hold. Never retry an obsolete image or run any more game code.
	if (Result != EQuestSnapshotCaptureResult::Captured)
	{
		UE_LOG(LogSimpleQuestActivation, Warning, TEXT("RequestSave: no quest state available for slot '%s'."), *SlotName);
		return;
	}
	if (UGameplayStatics::SaveDataToSlot(Image, Destination, 0))
	{
		UE_LOG(LogSimpleQuestActivation, Log, TEXT("RequestSave: wrote slot '%s' from level '%s'."), *SlotName, *Level.ToString());
	}
}

void UQuickStartSaveSubsystem::RequestLoad(const FString& SlotName)
{
	// Keep the file local through restore notifications. Only an accepted
	// snapshot transfers ownership to the next world's delivery window.
	const auto Save = ResolveSlot(SlotName).Read;
	if (!Save.IsValid())
	{
		UE_LOG(LogSimpleQuestActivation, Warning, TEXT("RequestLoad: no save in slot '%s'."), *SlotName);
		return;
	}

	// *** ORDER IS IMPORTANT. *** ApplyQuestSnapshot with bRestoreOnNextLevelLoad has to run BEFORE the level opens:
	// it applies the data now and leaves the per-graph rebuild staged for the reload, so the world reconstructs itself
	// and catch-up fires as components subscribe at spawn. Opening first would restore into a world about to be thrown
	// away.
	if (!USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(GetGameInstance(), Save->Snapshot, true)) return;
	PendingRestore = Save.Get();
	PendingSession = GetGameInstance()->GetSubsystem<UQuestStateSubsystem>()->GetSessionGeneration();
	ReceivingWorld.Reset();
	DeliveredTargets.Reset();
	ArmRestoreConsumption();

	if (Save->LevelName.IsNone())
	{
		UE_LOG(LogSimpleQuestActivation, Warning,
			TEXT("RequestLoad: slot '%s' records no level - written before saves carried one. Reopening the current level."), *SlotName);
		UGameplayStatics::OpenLevel(GetGameInstance(), FName(*UGameplayStatics::GetCurrentLevelName(GetGameInstance(), true)));
		return;
	}

	UGameplayStatics::OpenLevel(GetGameInstance(), Save->LevelName);
}

bool UQuickStartSaveSubsystem::HasSave(const FString& SlotName) const
{
	return ResolveSlot(SlotName).Read.IsValid();
}

bool UQuickStartSaveSubsystem::RegisterSaveTarget(const TScriptInterface<IQuickStartSaveTarget>& Target)
{
	UObject* Object = Target.GetObject();
	if (!Object)
	{
		UE_LOG(LogSimpleQuestActivation, Warning,
			TEXT("RegisterSaveTarget: called with an unset target. Nothing was registered, so this object will "
				 "neither contribute to a save nor receive a restore."));
		return false;
	}

	SaveTargets.AddUnique(Object);

	// CATCH-UP, the same shape a quest observer uses: something arriving after the state was staged still receives it.
	// That lets a character call this from BeginPlay without knowing whether it spawned into a fresh game or a restored one.
	const auto* State = GetGameInstance()->GetSubsystem<UQuestStateSubsystem>();
	if (PendingRestore && (!State || State->GetSessionGeneration() != PendingSession))
	{
		PendingRestore = nullptr;
		ReceivingWorld.Reset();
		DeliveredTargets.Reset();
	}
	if (PendingRestore && ReceivingWorld.IsValid() && Object->GetWorld() == ReceivingWorld.Get() &&
		!DeliveredTargets.Contains(Object))
	{
		DeliveredTargets.Add(Object);
		IQuickStartSaveTarget::Execute_ApplySaveData(Object, PendingRestore);
		return true;
	}
	return false;
}

void UQuickStartSaveSubsystem::ArmRestoreConsumption()
{
	if (PostWorldInitHandle.IsValid()) return;   // idempotent, same as the manager's arm
	PostWorldInitHandle = FWorldDelegates::OnPostWorldInitialization.AddUObject(this, &UQuickStartSaveSubsystem::HandleWorldInitForRestore);
}

void UQuickStartSaveSubsystem::HandleWorldInitForRestore(UWorld* World, const UWorld::InitializationValues)
{
	if (!World || !World->IsGameWorld() || World->GetGameInstance() != GetGameInstance()) return;

	ReceivingWorld = World;
	FWorldDelegates::OnPostWorldInitialization.Remove(PostWorldInitHandle);
	PostWorldInitHandle.Reset();

	// *** THE RESTORE IS A WAVE, NOT A STANDING STATE. *** Targets register from BeginPlay - after world init,
	// before the first tick - so hold the staged save across that window and consume it on the next tick. Anything
	// registering later spawned into an ongoing session and initializes itself rather than being handed save-time
	// state that has since gone stale.
	TWeakObjectPtr<UQuickStartSaveSubsystem> WeakThis(this);
	World->GetTimerManager().SetTimerForNextTick([WeakThis, Expected = TWeakObjectPtr<UQuickStartSaveGame>(PendingRestore), Target = TWeakObjectPtr<UWorld>(World)]()
	{
		if (UQuickStartSaveSubsystem* Self = WeakThis.Get(); Self && Target.IsValid() && Target.Get() == Self->GetWorld() && Expected.Get() == Self->PendingRestore)
		{
			UE_LOG(LogSimpleQuestActivation, Log,
				TEXT("Restore wave complete - %d target(s) registered. Clearing the staged save."), Self->SaveTargets.Num());
			Self->PendingRestore = nullptr;
			Self->ReceivingWorld.Reset();
			Self->DeliveredTargets.Reset();
		}
	});
}

void UQuickStartSaveSubsystem::Deinitialize()
{
	if (PostWorldInitHandle.IsValid())
	{
		FWorldDelegates::OnPostWorldInitialization.Remove(PostWorldInitHandle);
		PostWorldInitHandle.Reset();
	}
	Super::Deinitialize();
}


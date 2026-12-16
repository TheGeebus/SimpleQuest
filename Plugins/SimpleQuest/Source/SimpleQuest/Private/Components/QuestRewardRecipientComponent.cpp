// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Components/QuestRewardRecipientComponent.h"
#include "Events/QuestRewardGrantedEvent.h"
#include "Subsystems/SignalSubsystem.h"

#include "Subsystems/QuestManagerSubsystem.h"
#include "GameFramework/Actor.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"

void UQuestRewardRecipientComponent::BeginPlay()
{
	Super::BeginPlay();
	if (SignalSubsystem)
		for (const auto& Pair : ReactsToRewardTypes)
			if (Pair.Key.IsValid())
				RewardSubscriptions.Add(SignalSubsystem->SubscribeMessage<FQuestRewardGrantedEvent>(Pair.Key, this,
					&UQuestRewardRecipientComponent::HandleRewardGranted, Pair.Value.Routing));
	if (auto* GI = GetWorld()->GetGameInstance())
		if (auto* Manager = GI->GetSubsystem<UQuestManagerSubsystem>()) Manager->RegisterRecipient(*this, true);
}

void UQuestRewardRecipientComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (auto* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr)
		if (auto* Manager = GI->GetSubsystem<UQuestManagerSubsystem>()) Manager->RegisterRecipient(*this, false);
	if (SignalSubsystem) SignalSubsystem->UnsubscribeListener(this);
	RewardSubscriptions.Reset();
	Super::EndPlay(EndPlayReason);
}

void UQuestRewardRecipientComponent::HandleRewardGranted(FGameplayTag Channel, const FQuestRewardGrantedEvent& Event)
{
	auto* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr;
	auto* Manager = GI ? GI->GetSubsystem<UQuestManagerSubsystem>() : nullptr;
	const auto* Publication = Manager ? Manager->PublishingReward : nullptr;
	if (Publication && Publication->Id == Event.Grant.DeliveryId)
	{
		if (Publication->Session != Manager->GetSessionGeneration() ||
			!Publication->Recipients.Contains(this) || !Manager->Recipients.Contains(this)) return;
	}
	else if (!DoesRewardTargetMe(Event.Grant)) return;
	if (IsRegistered()) OnRewardGranted.Broadcast(Event.Grant);
}

bool UQuestRewardRecipientComponent::ListensTo(FGameplayTag Type) const
{
	return SignalSubsystem && SignalSubsystem->HasChannelRoute(Type, RewardSubscriptions);
}

bool UQuestRewardRecipientComponent::ApplyQuestReward_Implementation(const FQuestRewardContext& Grant)
{
	// An opted-in component still has to confirm that it actually applied the grant.
	return false;
}

bool UQuestRewardRecipientComponent::DoesRewardTargetMe_Implementation(const FQuestRewardContext& Grant) const
{
	// The manager resolves ambiguity across matching receivers.
	if (!Grant.Recipient.IsValid()) return true;

	const AActor* Owner  = GetOwner();
	const AActor* Target = Grant.Recipient.Get();
	// Targeted at my owner, or at an actor that owns my owner (e.g. the controller of my pawn).
	return Target == Owner || (Owner && Target == Owner->GetOwner());
}
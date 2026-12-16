// SPDX-License-Identifier: MIT
#pragma once

namespace QuestCompilePublicationTests
{
struct FQuestWatch
{
	TStrongObjectPtr<UQuestEditingStartObserver> Events{NewObject<UQuestEditingStartObserver>()};
	UQuestObserverComponent* Observer;
	FQuestWatch(const FQuestWorld& Game, const FGameplayTagContainer& Tags, bool Cancel = false)
	{
		AActor* Owner = Game.World->SpawnActor<AActor>();
		Observer = NewObject<UQuestObserverComponent>(Owner);
		for (auto Tag : Tags) Observer->AddObservedTag(Tag, {});
		Observer->OnQuestStarted.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnObservedStart);
		if (Cancel) Events->FirstStart = [this, Tags] { for (auto Tag : Tags) Observer->RemoveObservedTag(Tag); };
		Owner->AddInstanceComponent(Observer);
		Observer->RegisterComponent();
		if (!Observer->HasBeenInitialized()) static_cast<UActorComponent*>(Observer)->InitializeComponent();
		if (!Owner->HasActorBegunPlay()) Owner->DispatchBeginPlay();
		Game.World->GetTimerManager().Tick(0.01f);
	}
	const FGameplayTagContainer& Active() const
	{
		return *FindFProperty<FStructProperty>(Observer->GetClass(), TEXT("ActiveQuestTags"))->ContainerPtrToValuePtr<FGameplayTagContainer>(Observer);
	}
};
}

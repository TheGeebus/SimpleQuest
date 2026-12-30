// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/Types/QuestNodeCall.h"
#include "Engine/GameInstance.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"

UWorld* FQuestNodeCall::GetWorld() const
{
	return Game ? Game->GetWorld() : nullptr;
}

UQuestManagerSubsystem* FQuestNodeCall::GetManager() const
{
	return Game ? Game->GetSubsystem<UQuestManagerSubsystem>() : nullptr;
}

UQuestStateSubsystem* FQuestNodeCall::GetQuestState() const
{
	return Game ? Game->GetSubsystem<UQuestStateSubsystem>() : nullptr;
}

USignalSubsystem* FQuestNodeCall::GetSignals() const
{
	return Game ? Game->GetSubsystem<USignalSubsystem>() : nullptr;
}

UWorldStateSubsystem* FQuestNodeCall::GetWorldState() const
{
	return Game ? Game->GetSubsystem<UWorldStateSubsystem>() : nullptr;
}

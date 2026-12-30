// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"

class UGameInstance;
class UQuestManagerSubsystem;
class UQuestStateSubsystem;
class USignalSubsystem;
class UWorld;
class UWorldStateSubsystem;

/**
 * What a quest node is handed each time it is called.
 *
 * A compiled node is shared: by every run of its placement, and by every game in the process that runs its questline. So a node
 * does not remember which game it is working for. It is told on each call, and this is what it is told.
 *
 * It carries the game. The placement's own record, and what the caller passed in, join it as they leave the node.
 *
 * Only UQuestManagerSubsystem makes one (MakeNodeCall), so a function that takes one can only be reached through the manager.
 */
struct SIMPLEQUEST_API FQuestNodeCall
{
	UGameInstance* GetGame() const { return Game; }
	UWorld* GetWorld() const;

	/** Each of these is null when the game is, or when it has no such subsystem. */
	UQuestManagerSubsystem* GetManager() const;
	UQuestStateSubsystem* GetQuestState() const;
	USignalSubsystem* GetSignals() const;
	UWorldStateSubsystem* GetWorldState() const;

private:
	friend class UQuestManagerSubsystem;

	/** Only until nothing but the manager calls into a node. See UQuestNodeBase::CallFromCachedGame. */
	friend class UQuestNodeBase;

	explicit FQuestNodeCall(UGameInstance* InGame) : Game(InGame) {}

	UGameInstance* Game = nullptr;
};

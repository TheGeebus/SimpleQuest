// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

// Execute a row plan against the Data Table it was computed for. The outbound mirror of QuestInPlaceApply, and it
// keeps that file's two contracts: refuse wholesale rather than apply the clean part, and let the CALLER own the
// transaction so an apply and everything around it form one undoable unit.

#include "CoreMinimal.h"
#include "Resolver/QuestInPlacePlan.h"

class UDataTable;

/**
 * Write the plan's rows into Destination: creates seeded from the struct's defaults, updates writing only the cells the
 * plan named. A structural batch replaces the table in one change notification and retains the values
 * of unrelated rows. As with any table rebuild, callers must re-fetch row addresses. Update-only batches keep the existing
 * row storage and write just the approved fields.
 *
 * Every change carries its normalized value. Applying never consults a second copy of the source.
 */
void ApplyQuestRowPlan(UDataTable& Destination, const FQuestInPlacePlan& Plan, FQuestApplyResult& OutResult);

// The reviewed plan now owns its input. Keep callers of the original helper source-compatible.
inline void ApplyQuestRowPlan(UDataTable& Destination, const FQuestInPlacePlan& Plan,
	const TMap<FString, const FQuestDataRow*>&, FQuestApplyResult& OutResult)
{
	ApplyQuestRowPlan(Destination, Plan, OutResult);
}

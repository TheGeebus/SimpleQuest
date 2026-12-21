// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Resolver/QuestRowApply.h"
#include "Resolver/QuestRowPlanner.h"

#include "DataTableEditorUtils.h"
#include "Engine/DataTable.h"
#include "Resolver/QuestDataBundle.h"
#include "Resolver/QuestRowRestore.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"


void ApplyQuestRowPlan(UDataTable& Destination, const FQuestInPlacePlan& Plan, FQuestApplyResult& OutResult)
{
	const UScriptStruct* RowStruct = Destination.GetRowStruct();
	if (!RowStruct || !Plan.Refusals.IsEmpty() || !Plan.AmbiguousKeys.IsEmpty())
	{
		OutResult.bRefused = true;
		return;
	}

	// Decode the whole batch before opening a transaction on the asset. A failed conversion
	// or a changed destination cannot leave earlier rows or partially built arrays behind.
	if (!QuestRowTargetUnchanged(Destination, Plan))
	{
		OutResult.bRefused = true;
		OutResult.Skipped.Add(TEXT("Reviewed row inputs changed. Please review the new plan."));
		return;
	}
	struct FWrite
	{
		FName Name;
		TUniquePtr<FStructOnScope> Row;
		bool bCreate;
		TArray<const FProperty*> Fields;
	};
	TArray<FWrite> Writes;
	TSet<FName> Destinations;
	TMap<FString, FProperty*> Fields;
	BuildQuestPropertyIndexByAuthoredName(RowStruct, Fields);
	const auto& Rows = Destination.GetRowMap();
	for (const FQuestNodePlanEntry& Entry : Plan.Entries)
	{
		const bool bCreate = Entry.Action == EQuestNodePlanAction::Create;
		if (!bCreate && (Entry.Action != EQuestNodePlanAction::Update || Entry.Changes.IsEmpty())) continue;
		const FName Name = Entry.DestinationRowName.IsNone() ? FName(*Entry.Key) : Entry.DestinationRowName;
		const uint8* Existing = Rows.FindRef(Name);
		if (bCreate == (Existing != nullptr))
		{
			OutResult.Skipped.Add(FString::Printf(TEXT("Row '%s' changed since preview. Re-plan the write."), *Entry.Key));
			OutResult.bRefused = true;
			return;
		}
		auto Row = MakeUnique<FStructOnScope>(RowStruct);
		uint8* Memory = Row->GetStructMemory();
		if (Existing) RowStruct->CopyScriptStruct(Memory, Existing);
		TArray<const FProperty*> Touched;
		for (const FQuestPropertyChange& Change : Entry.Changes)
		{
			const FProperty* Field = Fields.FindRef(Change.Property);
			if (!Field || !RestoreQuestCellForTable(Field, Field->ContainerPtrToValuePtr<void>(Memory), Change.IncomingValue))
			{
				OutResult.Skipped.Add(FString::Printf(TEXT("Cannot apply '%s' on row '%s'."), *Change.Property, *Entry.Key));
				OutResult.bRefused = true;
				return;
			}
			Touched.Add(Field);
		}
		bool Duplicate = false;
		Destinations.Add(Name, &Duplicate);
		if (Duplicate)
		{
			OutResult.bRefused = true;
			OutResult.Skipped.Add(FString::Printf(TEXT("Duplicate write to row '%s'."), *Name.ToString()));
			return;
		}
		Writes.Add(FWrite{Name, MoveTemp(Row), bCreate, MoveTemp(Touched)});
	}

	if (Writes.IsEmpty()) return;
	if (Writes.ContainsByPredicate([](const FWrite& Write) { return Write.bCreate; }))
	{
		// CreateTableFromRawData empties its destination. Keep an independent image
		// and stable iteration order up to the single, table-wide notification.
		TMap<FName, const uint8*> Image;
		TArray<TUniquePtr<FStructOnScope>> Kept;
		for (const auto& Existing : Rows)
		{
			if (Destinations.Contains(Existing.Key))
			{
				// Keep the row's position. Its staged replacement already owns the complete value.
				Image.Add(Existing.Key, nullptr);
				continue;
			}
			auto Copy = MakeUnique<FStructOnScope>(RowStruct);
			RowStruct->CopyScriptStruct(Copy->GetStructMemory(), Existing.Value);
			Image.Add(Existing.Key, Copy->GetStructMemory());
			Kept.Add(MoveTemp(Copy));
		}
		for (const auto& Write : Writes) Image.Add(Write.Name, Write.Row->GetStructMemory());
		Destination.Modify(false);
		const auto Errors = Destination.CreateTableFromRawData(Image, Destination.RowStruct.Get());
		if (!Errors.IsEmpty())
		{
			OutResult.Skipped.Append(Errors);
			OutResult.bRefused = true;
			return;
		}
	}
	else
	{
		Destination.Modify(false);
		for (const auto& Write : Writes)
		{
			uint8* Row = Rows.FindChecked(Write.Name);
			for (const auto* Field : Write.Fields)
				Field->CopyCompleteValue_InContainer(Row, Write.Row->GetStructMemory());
		}
		Destination.HandleDataTableChanged(NAME_None);
	}
	for (const auto& Write : Writes)
	{
		if (Write.bCreate) ++OutResult.EntitiesCreated;
		OutResult.PropertiesWritten += Write.Fields.Num();
	}
	FDataTableEditorUtils::BroadcastPostChange(&Destination, FDataTableEditorUtils::EDataTableChangeInfo::RowList);
}

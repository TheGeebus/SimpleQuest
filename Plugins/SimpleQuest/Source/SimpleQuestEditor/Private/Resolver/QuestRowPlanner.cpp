// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Resolver/QuestRowPlanner.h"
#include "Resolver/QuestDataValueBuilder.h"
#include "Resolver/QuestRowRestore.h"

#include "SimpleQuestLog.h"
#include "UObject/StructOnScope.h"
#include "Engine/DataTable.h"
#include "Resolver/QuestBundleDiff.h"
#include "Resolver/QuestMappingSource.h"
#include "Resolver/QuestDataBundle.h"
#include "Resolver/QuestImportMapping.h"
#include "Resolver/QuestInPlacePlan.h"
#include "UObject/UnrealType.h"


struct FQuestRowReview
{
	FQuestDataBundle Source;
	TWeakObjectPtr<const UQuestImportMapping> Mapping;
	TArray<FString> Dependencies;

	void AddCell(const FQuestDataValue& Value)
	{
		Dependencies.Add(LexToString(static_cast<uint8>(Value.Kind)));
		switch (Value.Kind)
		{
		case EQuestDataValueKind::Text:
			Dependencies.Add(FTextInspector::GetNamespace(Value.Text).Get(FString()));
			Dependencies.Add(FTextInspector::GetKey(Value.Text).Get(FString()));
			if (const auto* Text = FTextInspector::GetSourceString(Value.Text)) Dependencies.Add(*Text);
			else Dependencies.Add(Value.Text.ToString());
			break;
		case EQuestDataValueKind::Tag: Dependencies.Add(Value.Tag.ToString()); break;
		case EQuestDataValueKind::TagContainer: Dependencies.Add(Value.TagContainer.ToString()); break;
		case EQuestDataValueKind::Bool: Dependencies.Add(LexToString(Value.bBool)); break;
		case EQuestDataValueKind::Array:
			Dependencies.Add(LexToString(Value.Elements.Num()));
			for (const auto& Element : Value.Elements) AddCell(Element);
			break;
		default: Dependencies.Add(Value.StringForm); break;
		}
	}

	void Capture(const UDataTable& Table, const UQuestImportMapping& Bindings, const FQuestDataBundle& Bundle)
	{
		Source = Bundle;
		Mapping = &Bindings;
		Dependencies = {Table.GetPathName(), Table.GetRowStruct()->GetPathName(), Bindings.GetPathName()};
		for (TFieldIterator<FProperty> It(Bindings.GetClass()); It; ++It)
		{
			if (!It->HasAnyPropertyFlags(CPF_Edit)) continue;
			FString Value;
			It->ExportText_InContainer(0,Value,&Bindings,nullptr,nullptr,PPF_None);
			Dependencies.Add(It->GetName());
			Dependencies.Add(MoveTemp(Value));
		}
		for (TFieldIterator<FProperty> It(Table.GetRowStruct()); It; ++It)
		{
			Dependencies.Add(Table.GetRowStruct()->GetAuthoredNameForField(*It));
			Dependencies.Add(It->GetCPPType());
		}
	}

	void AddRow(const FQuestDataRow& Row, FName Name, const TMap<FString,FProperty*>& Fields, const uint8* Existing)
	{
		Dependencies.Add(Row.Key);
		Dependencies.Add(Row.bSemanticKey ? TEXT("external") : TEXT("guid"));
		Dependencies.Add(Name.ToString());
		Dependencies.Add(Existing ? TEXT("update") : TEXT("create"));
		TArray<FString> Columns;
		Row.Cells.GetKeys(Columns);
		Columns.Sort();
		Dependencies.Add(LexToString(Columns.Num()));
		for (const auto& Column : Columns)
		{
			const auto& Value = Row.Cells.FindChecked(Column);
			Dependencies.Add(Column);
			AddCell(Value);
			if (!Existing || Value.Kind == EQuestDataValueKind::Empty) continue;
			if (const auto* Prop = Fields.FindRef(Column)) AddCell(BuildQuestDataValue(Prop, Prop->ContainerPtrToValuePtr<void>(Existing), nullptr));
		}
	}
};

// Compare the edits too. A caller can retain and edit a public plan independently
// of the immutable input snapshot used to re-plan its destination.
static TArray<FString> DescribeRowWrites(const FQuestInPlacePlan& Plan)
{
	FQuestRowReview Writes;
	for (const auto& Entry : Plan.Entries)
	{
		Writes.Dependencies.Add(Entry.Key);
		Writes.Dependencies.Add(Entry.DestinationRowName.ToString());
		Writes.Dependencies.Add(LexToString(static_cast<uint8>(Entry.Action)));
		Writes.Dependencies.Add(LexToString(Entry.Changes.Num()));
		for (const auto& Change : Entry.Changes)
		{
			Writes.Dependencies.Add(Change.Property);
			Writes.Dependencies.Add(LexToString(static_cast<uint8>(Change.Kind)));
			Writes.AddCell(Change.IncomingValue);
		}
	}
	return MoveTemp(Writes.Dependencies);
}

bool QuestRowsMatchReview(const FQuestInPlacePlan& Reviewed, const FQuestInPlacePlan& Current)
{
	const auto Same = [](const TArray<FString>& A, const TArray<FString>& B)
	{
		if (A.Num() != B.Num()) return false;
		for (int32 Index = 0; Index < A.Num(); ++Index)
			if (!A[Index].Equals(B[Index], ESearchCase::CaseSensitive)) return false;
		return true;
	};
	return Reviewed.RowReview && Current.RowReview && Reviewed.Direction == Current.Direction
		&& Reviewed.DestinationAssetPath.Equals(Current.DestinationAssetPath, ESearchCase::CaseSensitive)
		&& Same(Reviewed.Refusals, Current.Refusals) && Same(Reviewed.AmbiguousKeys, Current.AmbiguousKeys)
		&& Same(Reviewed.RowReview->Dependencies, Current.RowReview->Dependencies)
		&& Same(DescribeRowWrites(Reviewed), DescribeRowWrites(Current));
}

bool QuestRowTargetUnchanged(const UDataTable& Destination, const FQuestInPlacePlan& Reviewed)
{
	const auto* Mapping = Reviewed.RowReview ? Reviewed.RowReview->Mapping.Get() : nullptr;
	if (!Mapping) return false;
	FQuestInPlacePlan Current;
	PlanQuestRowsIntoTable(Reviewed.RowReview->Source, Destination, *Mapping, Current);
	return QuestRowsMatchReview(Reviewed,Current);
}

void PlanQuestRowsIntoTable(const FQuestDataBundle& Bundle, const UDataTable& Destination,
							const UQuestImportMapping& Mapping, FQuestInPlacePlan& OutPlan)
{
	OutPlan.Direction = EQuestPlanDirection::IntoTable;

	// Recorded by the PLANNER, not its callers: the planner is the one holding the destination, and stamping it before the
	// first refusal means even a plan that dies on the row struct still says which table it died on.
	OutPlan.DestinationAssetPath = Destination.GetPathName();

	const UScriptStruct* RowStruct = Destination.GetRowStruct();
	if (!RowStruct)
	{
		OutPlan.Refusals.Add(FString::Printf(TEXT("'%s' has no row struct - there is no layout to write into"),
			*Destination.GetName()));
		return;
	}

	// The flat studio-vocabulary table is the ONLY thing a row write consumes. Its absence means reverse mapping never
	// ran, which would otherwise be discovered one row at a time as a wall of unmatched columns.
	const FQuestDataTable* Content = Bundle.TablesByType.Find(TEXT("content"));
	if (!Content)
	{
		OutPlan.Refusals.Add(TEXT("this bundle has no flat 'content' table - it was never restated in the destination's "
			"vocabulary, so there is nothing addressable to write"));
		return;
	}
	
	// Asked ONCE against the destination rather than once per row, because a column either fits the struct or never will.
	auto Review = MakeShared<FQuestRowReview>();
	Review->Capture(Destination, Mapping, Bundle);
	OutPlan.RowReview = Review;
	TMap<FString,FProperty*> Fields;
	BuildQuestPropertyIndexByAuthoredName(RowStruct,Fields);
	TSet<FString> StructColumns;
	for (TFieldIterator<FProperty> It(RowStruct); It; ++It)
	{
		StructColumns.Add(RowStruct->GetAuthoredNameForField(*It));
	}
	TSet<FString> BoundColumns;
	for (const FQuestColumnBinding& Binding : Mapping.Bindings)
	{
		BoundColumns.Add(Binding.SourceColumn.ToString());
	}
	// A column consumed by two bindings cannot safely express deletion.
	for (const auto& Wire : Mapping.WireBindings)
	{
		if (Wire.SourceColumn.IsNone()) continue;
		const FString Column = Wire.SourceColumn.ToString();
		if (BoundColumns.Contains(Column) || Wire.SourceColumn == Mapping.KeyColumn ||
			Wire.SourceColumn == Mapping.DiscriminatorColumn)
		{
			OutPlan.Refusals.Add(FString::Printf(TEXT("Wire column '%s' has multiple owners."), *Column));
			continue;
		}
		BoundColumns.Add(Column);
	}

	// A column with nowhere to land splits by WHOSE claim it is. One the recipe BOUND is a disagreement between the
	// recipe and the destination - the author said this column carries a property and the struct has no such field, so
	// the write would drop it silently. One that merely passed through under our own name is the destination declining
	// to model something, which is theirs to decline. Refuse the first, report the second.
	TSet<FString> MissingBound;
	TSet<FString> MissingUnbound;
	for (const FQuestDataRow& Row : Content->Rows)
	{
		for (const TPair<FString, FQuestDataValue>& Cell : Row.Cells)
		{
			// Structural, never a destination field. The recipe's KEY COLUMN belongs with them: when the destination
			// has no such field the refusal above already says so, in more useful words, and when it does have one this
			// scan never fires for it.
			if (Cell.Key == TEXT("class") || Cell.Key == TEXT("graph")) continue;
			if (!Mapping.KeyColumn.IsNone() && Cell.Key == Mapping.KeyColumn.ToString()) continue;
			if (StructColumns.Contains(Cell.Key)) continue;
			(BoundColumns.Contains(Cell.Key) ? MissingBound : MissingUnbound).Add(Cell.Key);
		}
	}
	for (const FString& Column : MissingBound)
	{
		OutPlan.Refusals.Add(FString::Printf(TEXT("the Mapping binds column '%s', which '%s' has no field for - every "
			"value written through it would be dropped"), *Column, *RowStruct->GetName()));
	}
	for (const FString& Column : MissingUnbound)
	{
		OutPlan.Warnings.Add(FString::Printf(TEXT("column '%s' has no field on '%s' and would not be written - the "
			"destination does not model it"), *Column, *RowStruct->GetName()));
	}

	const TMap<FName, uint8*>& ExistingRows = Destination.GetRowMap();

	FQuestTableKeys Keys;
	FString Error, Ambiguous;
	if (!Keys.Index(Destination, Mapping.KeyColumn, Error, Ambiguous))
	{
		if (!Ambiguous.IsEmpty()) OutPlan.AmbiguousKeys.AddUnique(Ambiguous);
		OutPlan.Refusals.Add(MoveTemp(Error));
		return;
	}

	// Names are case-insensitive in a DataTable. Reserve the resolved write addresses
	// before diffing so no iterator order can give one claimant ownership of a row.
	TMap<FName, FString> Claimed;
	auto Address = [&Keys](const FString& Key)
	{
		const auto* Existing = Keys.RowFor(Key);
		return Existing ? *Existing : FName(*Key);
	};
	for (const auto& Row : Content->Rows)
	{
		const FName Name = Address(Row.Key);
		if (const FString* Other = Claimed.Find(Name))
		{
			OutPlan.AmbiguousKeys.AddUnique(*Other);
			OutPlan.AmbiguousKeys.AddUnique(Row.Key);
			OutPlan.Refusals.Add(FString::Printf(TEXT("Keys '%s' and '%s' target the same table row '%s'."),
				**Other, *Row.Key, *Name.ToString()));
		}
		else Claimed.Add(Name, Row.Key);
	}

	for (const FQuestDataRow& Row : Content->Rows)
	{
		if (OutPlan.AmbiguousKeys.Contains(Row.Key)) continue;

		FQuestNodePlanEntry Entry;
		Entry.Key       = Row.Key;
		Entry.ClassName = Mapping.DiscriminatorColumn.IsNone() ? FString() : Row.Get(Mapping.DiscriminatorColumn.ToString());

		const FName RowName = Address(Row.Key);
		const bool bMatches = Keys.RowFor(Row.Key) != nullptr;
		uint8* const* Existing = bMatches ? ExistingRows.Find(RowName) : nullptr;
		Entry.DestinationRowName = RowName;
		Review->AddRow(Row, RowName, Fields, Existing ? *Existing : nullptr);

		if (!Existing || !*Existing)
		{
			// Naming a new row after their key is only safe if that name is free. Taken by a row we did NOT match means
			// it is somebody else's, and AddRow would overwrite it without a word - so this one row is refused rather
			// than the whole plan, the same shape the ambiguity refusal above uses.
			if (ExistingRows.Contains(RowName))
			{
				OutPlan.Refusals.Add(FString::Printf(TEXT("'%s' would be a new row, but a row of that name already "
					"exists carrying a different key - writing it would overwrite theirs"), *Row.Key));
				continue;
			}

			// A create is a typed update of a fresh row, including its key.
			Entry.Action = EQuestNodePlanAction::Create;
			FStructOnScope Defaults(RowStruct);
			DiffQuestContainerAgainstRow(RowStruct, Defaults.GetStructMemory(), Row, FString(), Entry, OutPlan);
			OutPlan.Entries.Add(MoveTemp(Entry));
			continue;
		}

		// On an existing row the identity is the match criterion, never an edit.
		Entry.Action = EQuestNodePlanAction::Update;
		FQuestDataRow ForDiff = Row;
		if (!Mapping.KeyColumn.IsNone()) { ForDiff.Cells.Remove(Mapping.KeyColumn.ToString()); }
		DiffQuestContainerAgainstRow(RowStruct, *Existing, ForDiff, FString(), Entry, OutPlan);
		OutPlan.Entries.Add(MoveTemp(Entry));
	}

	// Everything else in the table belongs to someone else. Counted so the plan can say how much of the table it is NOT
	// talking about - a number a reviewer needs before trusting a write into a shared asset.
	for (const TPair<FName, uint8*>& Existing : ExistingRows)
	{
		// Claimed on the SAME basis the match used, or the count contradicts the plan sitting above it.
		const FString* Key = Claimed.Find(Existing.Key);
		if (!Key || !Keys.RowFor(*Key)) ++OutPlan.UnclaimedRowCount;
	}

	// A flat row struct cannot hold these, and the reverse mapping deliberately leaves them out of the content table.
	// Reported rather than refused: it is a limit of the DESTINATION, not a fault in the graph - but silence here is
	// exactly the invisible data loss this whole arc exists to prevent.
	if (Bundle.Edges.Num() > 0)
	{
		OutPlan.Warnings.Add(FString::Printf(TEXT("%d relationship(s) no column binding covers cannot be written to a "
			"flat table and would be lost"), Bundle.Edges.Num()));
	}
	int32 ChildTables = 0;
	for (const TPair<FString, FQuestDataTable>& Table : Bundle.TablesByType)
	{
		if (Table.Key != TEXT("content") && Table.Key != TEXT("questline_graph")) { ChildTables += Table.Value.Rows.Num(); }
	}
	if (ChildTables > 0)
	{
		OutPlan.Warnings.Add(FString::Printf(TEXT("%d nested object row(s) have no destination in a flat row struct and "
			"would be lost"), ChildTables));
	}
	
	// Only when something would ACTUALLY be lost. A table always lacks a home for the questline's own row, so warning
	// on the row's mere existence fires every single time - and a warning that always fires is furniture, which costs
	// more than it saves the first time the banner carries something real. Cells are Empty at their default by
	// contract, so a self row of nothing-but-defaults has nothing to lose.
	if (const FQuestDataTable* Self = Bundle.TablesByType.Find(TEXT("questline_graph")))
	{
		int32 Authored = 0;
		for (const FQuestDataRow& Row : Self->Rows)
		{
			for (const TPair<FString, FQuestDataValue>& Cell : Row.Cells)
			{
				if (Cell.Key == TEXT("class")) continue;   // structural - describes the row, not authored content
				if (Cell.Value.Kind != EQuestDataValueKind::Empty) { ++Authored; }
			}
		}
		if (Authored > 0)
		{
			OutPlan.Warnings.Add(FString::Printf(TEXT("%d authored questline propert(ies) - QuestlineID, display data, "
				"questline rewards - have no row to be written into and would not reach that table. A table describes "
				"nodes, not the asset holding them."), Authored));
		}
	}
}


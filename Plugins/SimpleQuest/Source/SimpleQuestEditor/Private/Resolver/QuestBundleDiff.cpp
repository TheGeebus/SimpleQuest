// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Resolver/QuestBundleDiff.h"

#include "Algo/AllOf.h"
#include "Resolver/QuestDataBundle.h"
#include "Resolver/QuestDataValueBuilder.h"
#include "Resolver/QuestInstancedChildren.h"
#include "Resolver/QuestNodeIdentity.h"
#include "Resolver/QuestReflectionUtils.h"
#include "Resolver/QuestRowRestore.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"


/** One-line human-readable form of a cell, for the plan's before/after columns. */
static FString DescribeValue(const FQuestDataValue& Value)
{
	switch (Value.Kind)
	{
	case EQuestDataValueKind::Empty:        return TEXT("<default>");
	case EQuestDataValueKind::Tag:          return Value.Tag.IsValid() ? Value.Tag.ToString() : TEXT("<none>");
	case EQuestDataValueKind::TagContainer: return Value.TagContainer.ToStringSimple();
	case EQuestDataValueKind::Text:         return Value.Text.ToString();
	case EQuestDataValueKind::Bool:         return Value.bBool ? TEXT("true") : TEXT("false");
	case EQuestDataValueKind::Array:
	{
		TArray<FString> Parts;
		for (const FQuestDataValue& Element : Value.Elements) Parts.Add(DescribeValue(Element));
		return FString::Printf(TEXT("[%s]"), *FString::Join(Parts, TEXT(", ")));
	}
	default: return Value.StringForm;
	}
}

static FString DescribeRemovedChild(const FQuestInstancedChild& Child)
{
	if (!Child.Object) return Child.TypeName();
	const UObject* Default = Child.Object->GetClass()->GetDefaultObject();
	TArray<FString> Fields;
	for (TFieldIterator<FProperty> It(Child.Layout()); It; ++It)
	{
		const FProperty* Property = *It;
		if (!IsAuthoredConfigProperty(Property) || IsQuestInstancedBearing(Property)) continue;
		const auto Data = BuildQuestDataValue(Property, Property->ContainerPtrToValuePtr<void>(Child.Object),
			Property->ContainerPtrToValuePtr<void>(Default));
		if (Data.Kind == EQuestDataValueKind::Empty) continue;
		Fields.Add(Property->GetName() + TEXT("=") + DescribeValue(Data));
	}
	return Fields.IsEmpty() ? Child.TypeName()
		: FString::Printf(TEXT("%s (%s)"), *Child.TypeName(), *FString::Join(Fields, TEXT(", ")));
}

void DiffQuestContainerAgainstRow(const UStruct* Layout, const void* Container, const FQuestDataRow& Row, const FString& PathPrefix,
	FQuestNodePlanEntry& Entry, FQuestInPlacePlan& OutPlan, const FQuestAbsentPolicyResolver& Policies)
{
	if (!Layout || !Container) return;

	// Only materialized if a Reset policy actually fires, which most rows never do.
	TUniquePtr<FStructOnScope> StructDefaults;
	TMap<FString, FProperty*> PropByAuthoredName;
	BuildQuestPropertyIndexByAuthoredName(Layout, PropByAuthoredName);

	for (const TPair<FString, FQuestDataValue>& Cell : Row.Cells)
	{
		const FString& Column = Cell.Key;
		// Structural - describes the row, not a property. "index" is the child's position in its owner's array: real
		// meaning, but not a property OF the child, and diffing it as one would report a reorder as a value edit.
		if (IsQuestStructuralColumn(Column)) continue;

		FProperty* Prop = PropByAuthoredName.FindRef(Column);
		if (!Prop)
		{
			// Only a column that actually CARRIES something is worth reporting as unmatched. Columns are declared for a
			// whole table, so an unbound bookkeeping column would otherwise warn once per ROW instead of once.
			if (Cell.Value.Kind != EQuestDataValueKind::Empty)
			{
				OutPlan.Warnings.Add(FString::Printf(TEXT("row '%s' column '%s' matches no property on %s - it would be ignored"),
					*Row.Key,
					*Column,
					*Layout->GetName()));
			}
			continue;
		}

		const void* LivePtr = Prop->ContainerPtrToValuePtr<void>(Container);

		// An ABSENT cell is the only place policy applies. The source declared the column and left it blank, which is a
		// statement about the default - but which default, and whether blank is permitted at all, is the recipe's call.
		// A cell that CARRIES a value overwrites the seed regardless, so policy never reaches it.
		const bool bAbsent = (Cell.Value.Kind == EQuestDataValueKind::Empty);
		const EQuestAbsentFieldPolicy Policy = bAbsent ? Policies.Resolve(FName(*Column)) : EQuestAbsentFieldPolicy::Preserve;
		if (bAbsent && Policy == EQuestAbsentFieldPolicy::Require)
		{
			OutPlan.Refusals.Add(FString::Printf(TEXT("row '%s' leaves '%s' blank, and the Mapping requires a value for it"),
				*Row.Key, *Column));
			continue;
		}

		// THE SEED IS THE POLICY. From the live value, an absent cell changes nothing; from the class default, it resets.
		// The comparison below is byte-for-byte the same either way - only its starting point moves.
		const void* SeedPtr = LivePtr;
		if (bAbsent && Policy == EQuestAbsentFieldPolicy::Reset)
		{
			// Export omits values matching the concrete type's defaults. An inherited editable property may
			// have a Blueprint default different from the default on the class that declared it.
			if (const UClass* RowClass = Cast<UClass>(Layout))
			{
				SeedPtr = Prop->ContainerPtrToValuePtr<void>(RowClass->GetDefaultObject());
			}
			else if (const UScriptStruct* RowStruct = Cast<UScriptStruct>(Layout))
			{
				if (!StructDefaults) StructDefaults = MakeUnique<FStructOnScope>(RowStruct);
				SeedPtr = Prop->ContainerPtrToValuePtr<void>(StructDefaults->GetStructMemory());
			}
		}

		// Compare through the PROPERTY, not the neutral value: FProperty::Identical knows each type's own equality, where
		// a value-level comparison must pick one rule for a Kind that deliberately fuses several types.
		void* Scratch = FMemory::Malloc(Prop->GetSize(), Prop->GetMinAlignment());
		Prop->InitializeValue(Scratch);
		Prop->CopyCompleteValue(Scratch, SeedPtr);
		FString Issue;
		const bool bRestored = bAbsent || (OutPlan.Direction == EQuestPlanDirection::IntoTable
			? RestoreQuestCellForTable(Prop, Scratch, Cell.Value, &Issue)
			: RestoreQuestCellForImport(Prop, Scratch, Cell.Value, Row.Key, Column, OutPlan.Warnings, &Issue));
		if (!bRestored)
		{
			Prop->DestroyValue(Scratch);
			FMemory::Free(Scratch);
			OutPlan.Refusals.Add(FString::Printf(TEXT("row '%s' column '%s' cannot be read as %s (value '%s')"),
				*Row.Key, *Column, *Prop->GetCPPType(), *(DescribeValue(Cell.Value) + (Issue.IsEmpty() ? FString() : TEXT(": ") + Issue))));
			continue;
		}
		const bool bIdentical = Prop->Identical(Scratch, LivePtr, PPF_None);
		const FQuestDataValue Incoming = BuildQuestDataValue(Prop, Scratch, nullptr);
		Prop->DestroyValue(Scratch);
		FMemory::Free(Scratch);
		if (bIdentical) continue;

		// A reset says WHY the value is what it is, not just what it is. Without that, "the source blanked this field"
		// and "the policy is resetting it to a default that happens to be blank" print identically - and they are
		// different decisions a designer might want to question. The VALUE is untouched; only its description changes.
		const FString Described = DescribeValue(Incoming);
		const bool bResetToDefault = bAbsent && Policy == EQuestAbsentFieldPolicy::Reset;

		FQuestPropertyChange Change;
		Change.Property      = PathPrefix.IsEmpty() ? Column : (PathPrefix + TEXT(".") + Column);
		Change.CurrentText   = DescribeValue(BuildQuestDataValue(Prop, LivePtr, nullptr));
		Change.IncomingText  = !bResetToDefault ? Described
							 : (Described.IsEmpty() ? FString(TEXT("<default>"))
													: FString::Printf(TEXT("<default> (%s)"), *Described));
		Change.IncomingValue = Incoming;   // what apply writes - never re-derived from the row
		Entry.Changes.Add(MoveTemp(Change));
	}
}

void DiffQuestObjectAgainstRow(const UObject* Object, const FQuestDataRow& Row, const FString& PathPrefix,
	FQuestNodePlanEntry& Entry, FQuestInPlacePlan& OutPlan, const FQuestAbsentPolicyResolver& Policies)
{
	// A UObject IS its own container - the property offsets are relative to the object pointer, exactly as they are
	// relative to a struct's memory. Only the layout has to be named separately.
	DiffQuestContainerAgainstRow(Object->GetClass(), Object, Row, PathPrefix, Entry, OutPlan, Policies);
}

/**
 * True when the bundle describes anything under this property - a row keyed exactly "<owner>/<prop>" (a direct instanced
 * object) or "<owner>/<prop>[..." (a container). This is the SAME rule the restore path applies before it touches a
 * property: a source declaring no children has said nothing about it, so the property is left alone. The plan has to
 * agree, or it describes an apply that will not happen.
 */
static bool BundleDeclaresChildrenUnder(const FQuestDataBundle& Bundle, const FString& PropPrefix)
{
	const FString Indexed = PropPrefix + TEXT("[");
	for (const TPair<FString, FQuestDataTable>& Table : Bundle.TablesByType)
	{
		for (const FQuestDataRow& Row : Table.Value.Rows)
		{
			if (Row.Key == PropPrefix || Row.Key.StartsWith(Indexed)) return true;
		}
	}
	return false;
}

void DiffQuestInstancedChildren(const UStruct* Layout, const void* Container, const FString& OwnerKey, const FString& PathPrefix,
	const FQuestDataBundle& Bundle, FQuestNodePlanEntry& Entry, FQuestInPlacePlan& OutPlan, const FQuestAbsentPolicyResolver& Policies)
{
	if (!Layout || !Container) return;

	// A nested child's path reads from the entry's top-level owner down: the parent's path, then the child's under it.
	auto PathUnderOwner = [&PathPrefix](const FString& Path) { return PathPrefix.IsEmpty() ? Path : PathPrefix + TEXT(".") + Path; };

	for (TFieldIterator<FProperty> It(Layout); It; ++It)
	{
		FProperty* Prop = *It;
		// The same filter that decided what became a child row on the way out.
		if (!Prop->HasAnyPropertyFlags(CPF_Edit) || Prop->HasAnyPropertyFlags(CPF_Transient | CPF_EditConst)) continue;
		if (!IsQuestInstancedBearing(Prop)) continue;

		const FString PropPrefix = FString::Printf(TEXT("%s/%s"), *OwnerKey, *Prop->GetName());
		TArray<FString> SourceOrder;
		const auto* Array = CastField<FArrayProperty>(Prop);
		const bool bLegacyArrayKeys = Array && CastField<FObjectProperty>(Array->Inner)
			&& GetQuestChildArrayOrder(Bundle, OwnerKey, Prop->GetName(), SourceOrder);
		if (SourceOrder.IsEmpty() && !BundleDeclaresChildrenUnder(Bundle, PropPrefix)) continue;

		TSet<FString> LiveKeys;
		TArray<FString> LiveOrder;
		ForEachQuestInstancedChild(Prop, Prop->ContainerPtrToValuePtr<void>(Container), OwnerKey, Prop->GetName(),
		[&](const FString& ChildKey, const FString& Path, const FQuestInstancedChild& Child, int32 ArrayOrdinal)
		{
			const FString RowKey = bLegacyArrayKeys ? OwnerKey + TEXT(".") + Path : ChildKey;
			LiveKeys.Add(RowKey);
			if (!SourceOrder.IsEmpty()) LiveOrder.Add(RowKey);
			const FString FullPath = PathUnderOwner(Path);
			FString ChildClass;
			const FQuestDataRow* ChildRow = FindQuestChildRow(Bundle, RowKey, ChildClass);
			if (!ChildRow)
			{
				// The source DOES describe this property's contents, and this child is not among them.
				FQuestPropertyChange Change;
				Change.Property     = FullPath;
				Change.CurrentText  = DescribeRemovedChild(Child);
				Change.Kind         = EQuestPropertyChangeKind::ChildRemoved;
				Change.IncomingText = TEXT("<removed>");
				Entry.Changes.Add(MoveTemp(Change));
				return;
			}
			const FString DeclaredType = Child.IsStruct() ? ChildRow->Get(TEXT("struct")) : ChildClass;
			const bool bChangesType = !DeclaredType.IsEmpty() && (Child.IsStruct()
				? Child.TypeName() != DeclaredType : Child.Layout() != ResolveQuestBundleClass(DeclaredType));
			if (bChangesType)
			{
				FQuestPropertyChange Change;
				Change.Property = FullPath;
				Change.Kind = EQuestPropertyChangeKind::ChildReplaced;
				Change.CurrentText = Child.TypeName();
				Change.IncomingText = DeclaredType;
				Entry.Changes.Add(MoveTemp(Change));
				return;
			}
			// One call for both shapes: the row comparison was already written against a layout and a container rather
			// than against a UObject, so a struct child needs no special case here - only its own layout and memory.
			const void* ChildContainer = Child.IsStruct() ? Child.Memory : static_cast<const void*>(Child.Object);
			DiffQuestContainerAgainstRow(Child.Layout(), ChildContainer, *ChildRow, FullPath, Entry, OutPlan, Policies);
			DiffQuestInstancedChildren(Child.Layout(), ChildContainer, RowKey, FullPath, Bundle, Entry, OutPlan, Policies);
		});
		if (!SourceOrder.IsEmpty() && LiveOrder.Num() == SourceOrder.Num() && LiveOrder != SourceOrder
			&& Algo::AllOf(SourceOrder, [&LiveKeys](const FString& Key) { return LiveKeys.Contains(Key); }))
		{
			FQuestPropertyChange& Change = Entry.Changes.AddDefaulted_GetRef();
			Change.Property = PathUnderOwner(Prop->GetName());
			Change.Kind = EQuestPropertyChangeKind::ChildReordered;
			Change.CurrentText = FString::Join(LiveOrder, TEXT(", "));
			Change.IncomingText = FString::Join(SourceOrder, TEXT(", "));
		}

		// Rows under this property with no live counterpart are additions.
		const FString Indexed = PropPrefix + TEXT("[");
		for (const TPair<FString, FQuestDataTable>& Table : Bundle.TablesByType)
		{
			for (const FQuestDataRow& Row : Table.Value.Rows)
			{
				if (Row.Key != PropPrefix && !Row.Key.StartsWith(Indexed)) continue;
				if (LiveKeys.Contains(Row.Key)) continue;
				// DIRECT children only - a grandchild's key carries a further '/' segment, and belongs to its own owner.
				if (Row.Key.RightChop(OwnerKey.Len() + 1).Contains(TEXT("/"))) continue;

				// A subobject row names its type in "class", a struct row in "struct" - show whichever the row carries.
				const FString ClassCell = Row.Get(TEXT("class"));
				FQuestPropertyChange Change;
				Change.Property     = PathUnderOwner(Row.Key.RightChop(OwnerKey.Len() + 1));
				Change.Kind         = EQuestPropertyChangeKind::ChildAdded;
				Change.CurrentText  = TEXT("<absent>");
				Change.IncomingText = ClassCell.IsEmpty() ? Row.Get(TEXT("struct")) : ClassCell;
				Entry.Changes.Add(MoveTemp(Change));
			}
		}
	}
}

void DiffQuestInstancedChildren(const UObject* Owner, const FString& OwnerKey, const FQuestDataBundle& Bundle,
	FQuestNodePlanEntry& Entry, FQuestInPlacePlan& OutPlan, const FQuestAbsentPolicyResolver& Policies)
{
	if (!Owner) return;
	DiffQuestInstancedChildren(Owner->GetClass(), Owner, OwnerKey, FString(), Bundle, Entry, OutPlan, Policies);
}

void ValidateQuestChildRows(const FQuestDataBundle& Bundle, const TMap<FString, const FQuestDataRow*>& NodeRows,
	FQuestInPlacePlan& Plan, const FQuestAbsentPolicyResolver& Policies)
{
	for (const auto& Table : Bundle.TablesByType)
	{
		if (Table.Key == TEXT("questline_graph")) continue;
		for (const FQuestDataRow& Row : Table.Value.Rows)
		{
			if (NodeRows.Contains(Row.Key)) continue;
			const FString ClassName = Row.Get(TEXT("class"));
			const FString StructName = Row.Get(TEXT("struct"));
			if (ClassName.IsEmpty() && StructName.IsEmpty()) continue;
			FQuestNodePlanEntry Scratch;
			if (UClass* Class = ResolveQuestBundleClass(ClassName))
			{
				DiffQuestObjectAgainstRow(Class->GetDefaultObject(), Row, {}, Scratch, Plan, Policies);
			}
			else if (const UScriptStruct* Type = ResolveQuestBundleStruct(StructName))
			{
				FStructOnScope Defaults(Type);
				DiffQuestContainerAgainstRow(Type, Defaults.GetStructMemory(), Row, {}, Scratch, Plan, Policies);
			}
			else
			{
				Plan.Refusals.Add(FString::Printf(TEXT("Unknown child type '%s' in row '%s'."),
					*(ClassName.IsEmpty() ? StructName : ClassName), *Row.Key));
			}
		}
	}
}

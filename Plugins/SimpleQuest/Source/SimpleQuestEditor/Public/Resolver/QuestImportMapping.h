// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

// The adopter's translation config: how a studio's own-shaped source data (usually a flat table whose rows are different
// node kinds distinguished by a "type" column) maps onto questline node properties. Two things: (1) which node kind each
// row is — a discriminator column + a value->class table; (2) which source column fills which node property — a flat
// binding list, bound once, each binding applying to every node kind that actually has a property by that name.

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "Nodes/QuestlineNodeBase.h"
#include "Resolver/QuestEdgeVerbs.h"
#include "QuestImportMapping.generated.h"

// On re-import into an existing asset, whether an absent/unmapped cell keeps the graph's current value or resets it.
// Teeth only in the in-place round-trip (a fresh import has no prior value); on a fresh import Preserve == Reset.
UENUM()
enum class EQuestAbsentFieldPolicy : uint8
{
	Preserve UMETA(DisplayName = "Preserve graph value"),		// default: absent -> leave the current value untouched
	Reset    UMETA(DisplayName = "Reset to default"),			// absent -> write the property's class default
	Require  UMETA(DisplayName = "Require (error if absent)")	// absent -> refuse the import (no partial asset)
};

// The absent-field policy resolved PER PROPERTY. Built from a recipe (its per-binding overrides plus its default), or left
// at its own default when no recipe is in play. Separate from the recipe itself because by the time a plan is computed the
// mapping has already run and renamed its columns to property names — the policy has to survive that rename, so it travels
// keyed the way the planner will ask for it.
struct FQuestAbsentPolicyResolver
{
	EQuestAbsentFieldPolicy Default = EQuestAbsentFieldPolicy::Preserve;
	TMap<FName, EQuestAbsentFieldPolicy> ByProperty;

	EQuestAbsentFieldPolicy Resolve(const FName Property) const
	{
		const EQuestAbsentFieldPolicy* Found = ByProperty.Find(Property);
		return Found ? *Found : Default;
	}
};

// One source column -> one node property. Applies to a row only when the row's resolved node class has a property of
// this name (bind once, land where it fits). Every field is a stable identifier the picker populates.
USTRUCT()
struct FQuestColumnBinding
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Binding")
	FName SourceColumn;

	UPROPERTY(EditAnywhere, Category = "Binding")
	FName TargetProperty;

	UPROPERTY(EditAnywhere, Category = "Binding")
	EQuestAbsentFieldPolicy AbsentPolicy = EQuestAbsentFieldPolicy::Preserve;
};

// One source column that declares RELATIONSHIPS instead of a property value: its cell holds the row key(s) this row connects
// to. A single key ("n_exit") or a paren list ("(a,b)") both parse. Synthesized into the same {From,Type,To} edges the edge
// table produces, so the routing core sees no difference — this is just the row-adjacent way to author the same thing.
USTRUCT()
struct FQuestWireBinding
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Wiring", meta = (GetOptions = "GetSampleColumnOptions"))
	FName SourceColumn;

	// The relationship kind: activates / outcome / feeds-prereq / deactivates.
	UPROPERTY(EditAnywhere, Category = "Wiring", meta = (GetOptions = "GetEdgeVerbOptions"))
	FName EdgeVerb = TEXT("activates");

	// Which output pin the edge leaves from. LEAVE EMPTY for "this node's default flow pin" — the importer picks the node's
	// first output of the verb's kind, so one binding wires every node type correctly. Pick a named outcome to branch.
	UPROPERTY(EditAnywhere, Category = "Wiring", meta = (GetOptions = "GetQualifierOptions"))
	FString Qualifier;
};

// One node kind: the class rows of this kind become, plus every discriminator value that routes to it. A studio's source may
// use several synonyms for one kind (e.g. "objective" and "task" both meaning Step); all live in Values. PrimaryValue is the
// one written back on reverse-export (the inverse of the many-to-one value->class map) — it MUST be one of Values.
USTRUCT()
struct FQuestDiscriminatorClass
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Row Kind")
	TSoftClassPtr<UQuestlineNodeBase> NodeClass;

	// Every discriminator value that routes to NodeClass. Usually one; more when a studio uses synonyms for one kind.
	UPROPERTY(EditAnywhere, Category = "Row Kind")
	TArray<FString> Values;

	// The value written back for this class on reverse-export (must be one of Values). Empty -> the first value is used.
	UPROPERTY(EditAnywhere, Category = "Row Kind")
	FString PrimaryValue;
};

UCLASS(BlueprintType)
class SIMPLEQUESTEDITOR_API UQuestImportMapping : public UDataAsset
{
	GENERATED_BODY()

public:
	// Editor-only cache of the CURRENT sample source's columns, refreshed by the details panel whenever the sample changes.
	// Feeds the GetOptions dropdowns below so every column field is PICKED from real data, never typed. Not a UPROPERTY —
	// it is never serialized; a recipe describes a shape, not the sample it was authored against.
	TArray<FString> SampleColumnCache;

	// Dropdown sources for the column/verb fields (UE's meta=(GetOptions=...) contract).
	UFUNCTION()
	TArray<FString> GetSampleColumnOptions() const { return SampleColumnCache; }

	// Editor-only cache of the pin names this recipe's data can actually route from — the structural flow pins plus every
	// outcome identity declared by the objective classes the sample's ObjectiveClass column references. Refreshed by the
	// details panel with the column cache. Not serialized.
	TArray<FString> SampleQualifierCache;

	UFUNCTION()
	TArray<FString> GetQualifierOptions() const { return SampleQualifierCache; }

	UFUNCTION()
	TArray<FString> GetEdgeVerbOptions() const { return QuestEdgeVerbs::Options(); }
	
	// ── Which node kind is each row? ─────────────────────────────────────────────────────────────────
	// The source column whose value names each row's node kind (the studio's "type"/"kind" column).
	UPROPERTY(EditAnywhere, Category = "Row Kind")
	FName DiscriminatorColumn;

	// Each node kind + the discriminator value(s) that route to it. One class may claim several values (studio synonyms).
	// A source discriminator value not covered by any entry here is an error at import (rows can't be silently dropped).
	UPROPERTY(EditAnywhere, Category = "Row Kind")
	TArray<FQuestDiscriminatorClass> DiscriminatorClasses;

	// The source column holding each row's semantic key (the studio's "id"/"quest_key" column). Optional. On import the key
	// is read from column 0 by the provider regardless; this records WHICH column that is so reverse-export writes the
	// preserved source key back into the studio's own key column. Empty -> reverse-export keys default to the exported GUID.
	UPROPERTY(EditAnywhere, Category = "Row Kind")
	FName KeyColumn;

	// ── Where does each row sit? ─────────────────────────────────────────────────────────────────────

	// The source column that says which Quest a row is inside. Optional. Each cell holds the key of that Quest's row, or
	// "root" for the top level. A blank cell leaves an existing node where it is and puts a new one at the top level.
	// Export writes this column for every row. With no column named, a source says nothing about nesting: re-importing
	// never moves a node, and new rows go to the top level.
	UPROPERTY(EditAnywhere, Category = "Nesting", meta = (GetOptions = "GetSampleColumnOptions"))
	FName NestingColumn;

	// ── Which source column fills which property? ────────────────────────────────────────────────────
	// Flat binding list, bound once. Each applies to every resolved class that has a matching property.
	UPROPERTY(EditAnywhere, Category = "Bindings")
	TArray<FQuestColumnBinding> Bindings;

	// Columns that declare wiring rather than property values (a studio's "next"/"unlocks" column). Each row's cell names the
	// target row key(s); one edge is synthesized per target, then the cell is stripped (it isn't a node property).
	UPROPERTY(EditAnywhere, Category = "Wiring")
	TArray<FQuestWireBinding> WireBindings;

	// Absent-case policy for a property that has no binding at all.
	UPROPERTY(EditAnywhere, Category = "Bindings")
	EQuestAbsentFieldPolicy DefaultAbsentPolicy = EQuestAbsentFieldPolicy::Preserve;

	// In-place re-import: keep nodes that exist in the asset but have no source row (the default keeps them).
	UPROPERTY(EditAnywhere, Category = "In-Place")
	bool bDeleteOrphanedNodes = false;
};
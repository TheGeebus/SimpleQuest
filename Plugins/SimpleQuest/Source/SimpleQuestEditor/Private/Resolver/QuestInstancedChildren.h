// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

// A source that describes a property's children sets its membership. Silence leaves the property alone.

#include "CoreMinimal.h"

struct FQuestDataBundle;
struct FQuestDataRow;

UScriptStruct* ResolveQuestBundleStruct(const FString& StructName);

enum class EQuestChildImportMode { Construct, Reconcile };

/**
 * Find the row describing one instanced child, by its full key, and report the class its "class" cell names. Returns null
 * when no table holds that key - which the caller treats as a source that never described the child, not as an error.
 */
const FQuestDataRow* FindQuestChildRow(const FQuestDataBundle& Bundle, const FString& ChildKey, FString& OutClass);

/** Keys in source array order. Legacy map children may use the dotted spelling. */
bool GetQuestChildArrayOrder(const FQuestDataBundle& Bundle, const FString& OwnerKey, const FString& PropertyName,
	TArray<FString>& OutKeys);

/**
 * The one reattach primitive, used by both the self row (QuestlineRewards) and per-node rows (Rewards).
 * Walk the layout's instanced-bearing properties. Reconcile keeps children with matching identity and type;
 * their values are handled by the caller's property change plan. Construct initializes children from source rows. Records every
 * child key it consumed into OutConsumed so P-final can cross-check against the contains edges (D1's completeness
 * property, kept as a tripwire rather than the reconstruction path).
 *
 * The general form walks any reflected container: a UObject's class over itself, or a script struct over its memory -
 * which is how one outcome's reward set, a struct value inside the questline's map, rebuilds its inline rewards through
 * the same array walk a node does rather than a copy of it. Outer is the object new subobjects are created under, and
 * is the owning UObject whichever container is being walked.
 */
void ReattachQuestInstancedChildren(const UStruct* Layout, void* Container, UObject* Outer, const FString& OwnerKey,
	const FQuestDataBundle& Bundle, TSet<FString>& OutConsumed, TArray<FString>& OutWarnings,
	EQuestChildImportMode Mode = EQuestChildImportMode::Construct);

/** The UObject case - every caller today. Forwards to the general form with the object as both container and outer. */
void ReattachQuestInstancedChildren(UObject* Owner, const FString& OwnerKey, const FQuestDataBundle& Bundle,
	TSet<FString>& OutConsumed, TArray<FString>& OutWarnings, EQuestChildImportMode Mode = EQuestChildImportMode::Construct);


// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

// The row-to-object writer: which class a row's "class" cell names, one cell onto one property, and a whole row onto a
// whole object. Everything that puts source data into a live UObject funnels through here, which is what makes "did the
// write actually happen?" a single answerable question rather than one each caller answers for itself.

#include "CoreMinimal.h"

struct FQuestDataRow;
struct FQuestDataValue;
class FProperty;

/**
 * Resolve a class named by a bundle cell. Bundle files carry SHORT names deliberately - they are what a studio reads and
 * diffs - so this tries the qualified form against our own script packages before falling back to the slow global search.
 */
UClass* ResolveQuestBundleClass(const FString& ClassName);
FString GetQuestBundleClassName(const UClass& Class);

/**
 * Write one cell onto one property, returning whether it ACTUALLY WROTE. The return is the contract: a caller that
 * dirties a package or counts a change must gate on it, because several arms deliberately decline - an Empty cell, a
 * type mismatch, an array whose elements did not all land - and leave the destination at its existing value.
 */
bool RestoreQuestCell(const FProperty* Prop, void* ValuePtr, const FQuestDataValue& Value, FString* Error = nullptr);

/** Stage a cell for export to a Data Table. Discard the scratch value on failure, including unresolved tags. */
bool RestoreQuestCellForTable(const FProperty* Prop, void* Scratch, const FQuestDataValue& Value, FString* Error = nullptr);

/**
 * RestoreQuestCell for an import, which also has to SAY what became of the cell. Adds a warning to OutWarnings for a value
 * that didn't read as its property's type, and one for each tag the written value holds that the project doesn't
 * register - kept, the way loading an asset keeps one. Creating a questline and planning a re-import both write through
 * here, so the two report the same cells in the same words.
 */
bool RestoreQuestCellForImport(const FProperty* Prop, void* ValuePtr, const FQuestDataValue& Value, const FString& RowKey,
	const FString& Column, TArray<FString>& OutWarnings, FString* Error = nullptr);

/**
 * Whether a bundle column describes the ROW rather than a property on it: "class" and "struct" name the type the row
 * rebuilds as, "graph" places a node, and "index" orders a child in its owner's array. Writing a row and comparing one
 * must skip the same set, so both ask here - a column one skips and the other doesn't gets reported as matching nothing.
 */
bool IsQuestStructuralColumn(const FString& Column);

/**
 * Restore a row's cells onto any reflected layout - a UObject's class or a script struct's contents. The UObject
 * overload forwards here; the split exists because an FInstancedStruct's contents are a child row exactly as a
 * subobject's are, and only the container type differs. OutWarnings gets what RestoreQuestCellForImport reports, and is
 * required so that no caller can write a row without hearing what didn't land.
 */
void RestoreQuestRowProperties(const UStruct* Layout, void* Memory, const FQuestDataRow& Row, TArray<FString>& OutWarnings);

/**
 * Apply every cell in Row to Target's matching UPROPERTY by column name. Skips structural columns and any column with no
 * matching property, so a stale table column cannot abort an import.
 */
void RestoreQuestRowProperties(UObject* Target, const FQuestDataRow& Row, TArray<FString>& OutWarnings);

/**
 * Re-express an incoming cell in the SAME typed form a live property produces, so the two can be compared meaningfully.
 * Exposed to pin the seed rule: a non-writing arm must leave the seed in place, which is what makes an absent cell mean
 * "unchanged" rather than "reset". Tests are its only caller - the diff path currently inlines an equivalent sequence.
 */
FQuestDataValue TypeQuestCellLikeProperty(const FProperty* Prop, const FQuestDataValue& Cell, const void* SeedPtr);

/**
 * Index a layout's properties by the name a SOURCE calls them. A Blueprint-authored row struct mangles its member names
 * with a GUID suffix ("type_4_5D85..."), while every bundle column carries the AUTHORED name - so FindPropertyByName,
 * which wants the real one, misses every column and reports a struct as having no fields at all. Silently: the miss
 * reads as "this column matches no property", which is a legitimate thing to say about a column that genuinely doesn't.
 *
 * Uniform across layout kinds on purpose - for a UClass the two spellings agree, so this costs one map and changes
 * nothing there.
 */
void BuildQuestPropertyIndexByAuthoredName(const UStruct* Layout, TMap<FString, FProperty*>& OutByName);


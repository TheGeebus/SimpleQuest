// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

// The ONE neutral bundle both routing halves speak and every format provider produces/consumes. Format-free and
// editor-type-free: no UEdGraph/node types here (that's routing-core territory), no file/format knowledge
// (that's the provider's). ExportRouting emits an FQuestDataBundle from the live graph; a provider WriteBundle
// serializes it; a provider ReadBundle reconstructs it; ImportRouting ingests it.

#include "CoreMinimal.h"
#include "QuestDataValue.h"

// One entity row: its key + structured cells by column name. ABSENT and present-Kind::Empty are DIFFERENT statements: a
// present Empty cell means the source declared the column and left it at its default, while no cell at all means the source
// never had that column. Both leave the destination property untouched on restore, so a consumer that only wants the value
// can ignore the difference - but one that must decide whether the source is asserting a default or saying nothing cannot.
// Get() returns a cell's plain-string value ("" for either case) - the convenience the routing core uses for structural
// columns (class / graph / QuestlineID), which are always string cells.
struct FQuestDataRow
{
	FString Key;
	TMap<FString, FQuestDataValue> Cells;

	// Structural-column string accessor (class / graph / QuestlineID - always plain-string cells). Reads Scalar, the
	// string field every provider populates for a string-valued cell.
	FString Get(const FString& Col) const
	{
		const FQuestDataValue* V = Cells.Find(Col);
		return V ? V->StringForm : FString();
	}
};

// One per-type entity table: the ordered column names (export lays out and guards against these; import parses them from
// the header line) along with the rows. No Stem field - the stem is the TablesByType key, the single source of truth.
struct FQuestDataTable
{
	TArray<FString> Columns;
	TArray<FQuestDataRow> Rows;

	// What the key column is CALLED at the source. Columns holds the VALUE columns only, so without this the name is consumed
	// by the parse and gone: a row carries the key's value, and nothing carried its name. A studio calls that column what it
	// likes - "id", "quest_key" - and a consumer that must offer it as a choice, or write the keys back under it, has no other
	// way to learn it. Empty when the table was BUILT rather than read (our own export), where writers fall back to "key".
	FString KeyColumn;
};

// One typed edge in the unified relationship table. Type carries the parenthesized qualifier (pin name / property path).
struct FQuestDataEdge
{
	FString From;
	FString Type;
	FString To;
};

// Everything a provider produces/consumes and the routing core emits/ingests. TablesByType is keyed by the snake_cased
// short type stem. KnotsCollapsed is a produce-time provenance stat (export sets it for its summary log; import ignores
// it, leaving 0).
struct FQuestDataBundle
{
	TMap<FString, FQuestDataTable> TablesByType;
	TArray<FQuestDataEdge> Edges;
	int32 KnotsCollapsed = 0;
	
	// True when the self row was FABRICATED rather than read. A DataTable has no self row, so one is synthesized to satisfy
	// the "exactly one questline row" rule - stamped with the table's asset name. That name is ours, not the author's, so a
	// consumer comparing identity must not treat it as something the source asserted.
	bool bSelfRowSynthesized = false;

	// WHAT THE SOURCE SPEAKS FOR. A re-import removes a wire only where the source had a way to keep it, and the three
	// members below say where that is. Every other wire already in the questline is left alone.

	// True when the source carried a list of connections, even an empty one. That list is the whole answer for every
	// wire leaving a node the source has a row for. A format with a list of connections sets this in ReadBundle, and
	// one whose wiring comes only from columns leaves it false. It is set for you when ReadBundle returns any edges.
	bool bHasEdgeTable = false;

	// Row key -> an edge type as the source writes it ("activates()", "outcome(Solved)"). A wiring column's cell is the
	// whole answer for that pin of that row, a blank cell included. Filled in by the Mapping's wire bindings and by the
	// unlock_* columns, never by a format.
	TMultiMap<FString, FString> StatedOutputsByRow;

	// Row key -> the kind of wire coming in that the source states in full ("feeds-prereq"), or empty for every wire
	// coming in. Filled in by the unlock_* columns, for the gate they make and for the row that gate guards.
	TMultiMap<FString, FString> StatedInputsByRow;
};


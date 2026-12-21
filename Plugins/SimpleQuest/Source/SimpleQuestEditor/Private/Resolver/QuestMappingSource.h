// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

// The source-column provider: "give me the columns this mapping source exposes" as one abstraction over two provenances —
// a foreign file read through a format provider, or a Data Table's row struct. Returns only column NAMEs (FName), never the
// neutral bundle types (which stay Private to the routing core). This is what feeds the mapping panel's source-column and
// discriminator-column dropdowns, so a designer selects from real columns instead of typing — the anti-corruption spine.

#include "CoreMinimal.h"
#include "Resolver/QuestPlanBroker.h"


class ISimpleQuestDataFormat;
class UDataTable;
class UQuestImportMapping;
struct FQuestDataBundle;

/**
 * Result of a column enumeration: the columns found, plus whether the source was readable and whether it is ambiguous.
 * The caller (panel or the import guard) refuses/warns on !bReadable or bHasDuplicateColumns rather than binding blindly.
 */
struct FQuestSourceColumns
{
	/** the source's value columns: the bindable ones, never the structural key column */
	TArray<FName> Columns;
	/**
	 * what this source calls its key column; None when it has none (a Data Table is keyed by row name) or when its
	 * tables disagree about the name
	 */
	FName KeyColumn;
	/** false = the source couldn't be read (bad folder / unloadable table / bad format) */
	bool bReadable = false;
	/**
	 * true = a column name appears more than once in one source table: data is ALREADY ambiguous (cells collapsed on
	 * parse); a blocking source-validity error
	 */
	bool bHasDuplicateColumns = false;
	/** human-readable reason when !bReadable or bHasDuplicateColumns */
	FText Error;
};

/**
 * Load the optional --mapping=<asset path> console arg. Null when absent (the source is already in our shape) or unloadable.
 * One definition shared by the import and export commands.
 */
const UQuestImportMapping* LoadQuestMappingArg(const TArray<FString>& Args);

/**
 * Foreign-file source: read the folder through the named format provider and collect the UNION of value columns across all
 * content tables (the self-row "questline_graph" table is excluded - it isn't a fanned-out source of node rows). A column
 * name repeated within one table's header is flagged bHasDuplicateColumns (the parse already collapsed its cells, so the
 * data is ambiguous). Runs a real ReadBundle - call it on source-descriptor change / Refresh, never per-frame.
 * KeyColumn is reported ALONGSIDE rather than among them: it is structural and never bindable, so it must stay out of
 * Columns, and it is the one column a key picker exists to name, so it must still be knowable.
 */
FQuestSourceColumns EnumerateForeignFileColumns(const FString& FormatName, const FString& SourceFolder);

/**
 * Distinct raw values found in one column of a foreign-file source — the discriminator column's actual value set, so the
 * value->class rows can be PICKED from the data instead of typed. Reads the folder through the format provider and collects
 * every distinct non-empty value of ColumnName across all content tables, in first-seen order (stable for the UI). Values
 * are returned RAW (un-normalized) — the caller displays them as-authored; matching against the class map normalizes. An
 * unreadable source / absent column yields an empty array (the panel shows no value rows, loudly, never typed guesses).
 */
TArray<FString> EnumerateColumnDistinctValues(const FString& FormatName, const FString& SourceFolder, const FName& ColumnName);

/**
 * Data Table source: walk the row struct's properties. No file I/O, no parse, cannot be stale (the struct is the authority).
 * Both binding sides are FProperty-shaped here — the purest no-typing case. A null/unloadable table yields bReadable=false.
 * KeyColumn comes back UNSET, and that is the honest answer: a Data Table is keyed by ROW NAME, not by a column. Designating
 * a row-struct field to carry the key is a separate decision, and its candidates are the returned Columns.
 */
FQuestSourceColumns EnumerateDataTableColumns(const TSoftObjectPtr<UDataTable>& SourceTable);

/**
 * Normalize a discriminator VALUE for matching: trim surrounding whitespace + fold case. The ONE definition both the
 * validation guard and QuestBundle_ApplyMapping use, so a value in the source and a key in the mapping match identically on both
 * sides — never two copies that could drift ("objective" vs "objective " silently mis-routing).
 */
FString NormalizeDiscriminatorValue(const FString& Raw);

/**
 * Build the discriminator-value -> node class map the guard validates against AND QuestBundle_ApplyMapping routes with — ONE builder so
 * the two never disagree on membership. Keyed by NormalizeDiscriminatorValue. Reports two authoring-time failures into
 * OutErrors: a value whose class won't resolve, and two raw keys that collide after normalization (many-to-one: "Step" and
 * "step " both fold to "step", which would silently overwrite). Returns true iff the map is clean (no errors added).
 */
bool BuildDiscriminatorClassMap(const UQuestImportMapping& Mapping, TMap<FString, UClass*>& OutClassByNormValue,
								TArray<FText>& OutErrors);

/**
 * The shared mapping-vs-source guard: the ONE rule set both the panel (edit-time, advisory -> readiness UI) and the import
 * path (bind-time, refuses -> the structural guarantee) enforce. Returns true iff the mapping can be applied to a source
 * exposing ActualColumns and ActualDiscriminatorValues without silent data loss; on false, OutErrors holds one entry per
 * problem. Source-agnostic: the panel passes the enumerated/cached source, the import passes the freshly-read actual data.
 * OutWarnings (optional) collects NON-FATAL advisories — legibility concerns that don't threaten correctness and so never
 * change the return value (e.g. the discriminator column also being bound to a property). Pass nullptr to ignore them.
 */
bool ValidateMappingAgainstSource(const UQuestImportMapping& Mapping, const TArray<FName>& ActualColumns,
								  const TArray<FString>& ActualDiscriminatorValues, TArray<FText>& OutErrors,
								  TArray<FText>* OutWarnings = nullptr);

/**
 * Select the format provider for an import/export op: a --format=<name> console arg (highest), else the project default,
 * else "TSV". Returns null (and logs the reason under LogPrefix) when a named format isn't registered — the caller refuses.
 * One definition shared by both the import and export prototypes; LogPrefix distinguishes their error messages.
 */
TUniquePtr<ISimpleQuestDataFormat> MakeQuestDataFormat(const TArray<FString>& Args, const TCHAR* LogPrefix);

/**
 * The format NAME an operation should use, resolved from a --format= argument, then the project default, then TSV.
 * Empty (and logged under LogPrefix) when a named format isn't registered. Separate from MakeQuestDataFormat because
 * an operation that takes a name rather than a provider - so its caller need not know the registry exists - still
 * needs the console's resolution order.
 */
FString ResolveQuestFormatNameFromArgs(const TArray<FString>& Args, const TCHAR* LogPrefix);

/**
 * WHERE a source lives — the one concept both provenances answer to. Transient by nature: a console arg or panel state,
 * never stored on the recipe (which describes a SHAPE, not a location). Kind selects which fields are meaningful.
 */
enum class EQuestEndpointKind : uint8
{
	ForeignFile,   // FormatName + Folder, read through a registered format provider
	DataTable,     // Table — an in-engine asset; no format, no folder
};

struct FQuestDataEndpoint
{
	EQuestEndpointKind Kind = EQuestEndpointKind::ForeignFile;
	FString FormatName;                  // ForeignFile only
	FString Folder;                      // ForeignFile only
	TSoftObjectPtr<UDataTable> Table;    // DataTable only
};

/**
 * WHERE the data came from has two shapes - FQuestDataEndpoint is private to the resolver, FQuestPlanEndpoint travels in
 * a Public header - and that split is only safe while the translation between them has ONE definition. Hand-copying it
 * field by field is what let three of five copy sites silently drop the DataTable, so a table plan published by one
 * caller could not be re-run by another.
 */
FQuestPlanEndpoint QuestPlanEndpointFrom(const FQuestDataEndpoint& Endpoint, const UQuestImportMapping* Mapping);

/**
 * The reverse. Kind is DERIVED rather than carried, so "a source naming a table IS a table source" is stated once and
 * a caller can never hand back an endpoint whose Kind disagrees with the fields it filled in.
 */
FQuestDataEndpoint QuestEndpointFromPlanSource(const FQuestPlanEndpoint& Source);

/**
 * Read whichever provenance the endpoint names into the neutral bundle — the single entry point the import path uses, so it
 * never has to know whether the data came from files or an asset. ForeignFile delegates to the format provider; DataTable
 * walks the row struct directly (no format, no I/O). Returns false with OutError set on any failure.
 */
bool ReadEndpointBundle(const FQuestDataEndpoint& Endpoint, FQuestDataBundle& OutBundle, FString& OutError,
	FName KeyColumn = NAME_None);

/** The table owns physical row names. Both directions must resolve the same typed semantic identity. */
class FQuestTableKeys
{
public:
	bool Index(const UDataTable& Table, FName Column, FString& Error, FString& Ambiguous);
	const FString* KeyFor(FName Row) const { return ByRow.Find(Row); }
	const FName* RowFor(const FString& Key) const
	{
		return bNameKey ? ByName.Find(FName(*Key)) : ByString.Find(Key);
	}

private:
	bool bNameKey = true;
	TMap<FName, FString> ByRow;
	TMap<FName, FName> ByName;
	TMap<FString, FName> ByString;
};

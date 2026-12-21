// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

// The in-place import pipeline as ONE callable operation, so the console command and the editor toolbar are both thin
// callers rather than one of them being the implementation. Nothing here logs or touches UI: outcomes come back as data
// and the caller decides how to say them, which is what lets a panel show what a log used to be the only witness to.

#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"
#include "QuestMappingSource.h"
#include "Resolver/QuestImportMapping.h"
#include "Resolver/QuestInPlacePlan.h"

class UQuestlineGraph;
class UQuestImportMapping;

struct FQuestImportRequest
{
	/** Where the data comes from - a folder read through a format provider, or a DataTable. */
	FQuestDataEndpoint Endpoint;

	/** Optional studio-shape translation. Absent means the source is already in our own shape. */
	const UQuestImportMapping* Mapping = nullptr;

	/** Whether the caller explicitly requested Reset independently of the mapping asset. */
	bool bResetAbsent = false;

	/** Permit deletion of nodes the source no longer mentions. Ignored while planning; only an apply can delete. */
	bool bDeleteOrphans = false;
};

struct FQuestImportOutcome
{
	FQuestInPlacePlan Plan;
	FQuestApplyResult ApplyResult;    // only meaningful when the run was asked to apply
	
	/**
	 * Read/mapping warnings from a run that produced NO PLAN - an unreadable source, a refused mapping, a bad bundle.
	 * Once a plan exists they are moved onto it, because a warning about the read is a warning about the plan the read
	 * produced, and leaving them in two places asked every caller to merge two lists. None of them did.
	 * So: non-empty here means the run stopped early, and Error says why.
	 */
	TArray<FString> Warnings;

	/** Non-empty when the run stopped BEFORE producing a plan - an unreadable source, a refused mapping, a bad bundle. */
	FString Error;

	/** True when a plan was produced. An apply that was refused by the plan's own refusals still reports true here. */
	bool bPlanned = false;

	/** True when the run was asked to apply AND the plan permitted it. */
	bool bApplied = false;
};

struct FQuestPreparedImport
{
	FQuestDataBundle Bundle;
	TMap<FString, const FQuestDataRow*> NodeRowsByKey;
};

bool QuestImport_PrepareInPlace(UQuestlineGraph& Target, const FQuestImportRequest& Request,
	FQuestPreparedImport& Prepared, FQuestImportOutcome& Out);
bool QuestImport_MatchesPreview(const FQuestInPlacePlan& Reviewed, const FQuestInPlacePlan& Current);
/** Replace a stale export preview and require a fresh confirmation before writing. */
bool QuestExport_ConfirmReview(FQuestInPlacePlan& Reviewed, const FQuestInPlacePlan& Current);
void QuestImport_ApplyInPlace(UQuestlineGraph& Target, const FQuestDataBundle& Bundle,
	const TMap<FString, const FQuestDataRow*>& NodeRowsByKey, FQuestImportOutcome& Out);

/**
 * Read a source into a validated bundle. Shared by the in-place and fresh-create paths so the read pipeline - provider,
 * mapping, wire bindings, flow conventions, structural validation - has exactly one definition and cannot drift between
 * them. OutNodeRowsByKey holds pointers INTO OutBundle, so the two must outlive each other's use together.
 */
bool QuestImport_ReadAndValidate(const FQuestDataEndpoint& Endpoint,
	const UQuestImportMapping* Mapping,
	FQuestDataBundle& OutBundle,
	TMap<FString,
	const FQuestDataRow*>& OutNodeRowsByKey,
	TSet<FString>& OutAllRowKeys,
	TArray<FString>& OutWarnings,
	FString& OutError);

/**
 * The absent-cell policy a run will use. Resolved by the CALLER rather than inside the run, because the caller reports
 * which mode it is in before any work happens, and a plan is only interpretable against the policy that produced it.
 */
FQuestAbsentPolicyResolver QuestImport_ResolvePolicies(const UQuestImportMapping* Mapping, bool bResetAbsent);

/**
 * Read, plan against Target, and optionally apply - the whole in-place operation as one call. ALWAYS re-reads: apply
 * needs the bundle a plan describes, and a source can move between a plan being reviewed and being run, so re-planning
 * is the only honest way to promise that what was reviewed is what executes.
 * The caller owns the transaction; ApplyQuestPlan deliberately does not open one.
 */
bool QuestImport_RunInPlace(UQuestlineGraph& Target, const FQuestImportRequest& Request, bool bApply, FQuestImportOutcome& Out);

/**
 * Everything the read pipeline does once a bundle exists - mapping, wire bindings, flow conventions, validation.
 * Split from QuestImport_ReadAndValidate so a caller supplying files in memory runs this exact path.
 */
bool QuestImport_ValidateBundle(const UQuestImportMapping* Mapping,
	FQuestDataBundle& OutBundle,
	TMap<FString, const FQuestDataRow*>& OutNodeRowsByKey,
	TSet<FString>& OutAllRowKeys,
	TArray<FString>& OutWarnings,
	FString& OutError);

/**
 * What creating a questline from a bundle produced. Counts are returned rather than logged so each caller reports in its
 * own voice - the console prints its round-trip verification hint, the module API logs a plain line.
 */
struct FQuestCreateOutcome
{
	// Preserve the borrowed result for callers. Verification never publishes an
	// asset, so the outcome itself owns the graph through the caller's last read.
	void Adopt(TStrongObjectPtr<UQuestlineGraph>&& Result)
	{
		Owner = MoveTemp(Result);
		Graph = Owner.Get();
	}
	UQuestlineGraph* Graph = nullptr;
	FString AssetName;
	FString AssetPath;
	int32 NodeCount = 0;
	bool bCompiled = false;
	bool bVerifiedByNameOnly = false;

private:
	TStrongObjectPtr<UQuestlineGraph> Owner;
};

/**
 * Creates a NEW questline asset from a bundle: asset via the factory, self row, nodes, pins, edges, then a double
 * compile. DELIBERATELY REFUSES rather than overwriting - updating an existing questline is what plan and apply are for.
 *
 * AssetNameSuffix is appended to BOTH the asset name and the authored QuestlineID field. The round-trip harness passes
 * "_RT" so a re-imported asset cannot collide with its source's compiled tag namespace; a plain import passes EMPTY,
 * because an adopter importing into a fresh project has no source to collide with. An empty QuestlineID cell stays
 * empty either way - GetEffectiveID() then falls back to the asset name, which already carries the suffix.
 */
bool QuestImport_CreateFromBundle(const FQuestDataBundle& Bundle,
	const TMap<FString, const FQuestDataRow*>& NodeRowsByKey,
	const FString& DestPackagePath,
	const FString& AssetNameSuffix,
	FQuestCreateOutcome& Out,
	TArray<FString>& OutWarnings,
	FString& OutError, const UQuestlineGraph* VerificationAuthor = nullptr);

/** The in-place operation from an already-read bundle. QuestImport_RunInPlace is this plus the endpoint read. */
bool QuestImport_RunInPlaceFromBundle(UQuestlineGraph& Target,
	FQuestDataBundle& Bundle,
	const TMap<FString, const FQuestDataRow*>& NodeRowsByKey,
	const TSet<FString>& AllRowKeys,
	const UQuestImportMapping* Mapping,
	const FQuestAbsentPolicyResolver& Policies,
	bool bDeleteOrphans,
	bool bApply,
	FQuestImportOutcome& Out);


// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Resolver/QuestExportOperations.h"
#include "ISimpleQuestEditorModule.h"

#include "Engine/DataTable.h"
#include "HAL/FileManager.h"
#include "Resolver/QuestExportTransaction.h"
#include "Misc/Paths.h"
#include "Quests/QuestlineGraph.h"
#include "Resolver/ISimpleQuestDataFormat.h"
#include "Resolver/QuestBundleTransforms.h"
#include "Resolver/QuestDataBundle.h"
#include "Resolver/QuestDataFormatIO.h"
#include "Resolver/QuestDataFormatRegistry.h"
#include "Resolver/QuestExportOutput.h"
#include "Resolver/QuestGraphExport.h"
#include "Resolver/QuestImportMapping.h"
#include "Resolver/QuestNodeIdentity.h"
#include "Resolver/QuestRowPlanner.h"
#include "Utilities/QuestlineGraphTraversalPolicy.h"
#include "Utilities/SimpleQuestEditorUtils.h"


FString QuestExport_RootDir()
{
	return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("QuestExport"));
}

FString QuestExport_FolderForKey(const FString& SanitizedKey)
{
	return FPaths::ConvertRelativePathToFull(QuestExport_RootDir() / SanitizedKey);
}

FString QuestExport_KeyFor(const UQuestlineGraph& Graph)
{
	return FSimpleQuestEditorUtilities::SanitizeQuestlineTagSegment(Graph.GetEffectiveID());
}

FString QuestExport_DerivedFolderFor(const UQuestlineGraph& Graph)
{
	const FString Key = QuestExport_KeyFor(Graph);
	return Key.IsEmpty() ? FString() : QuestExport_FolderForKey(Key);
}

// Guards a destination the USER chose. The containment guard cannot serve here - it exists to prove a DERIVATION, and
// there is no derivation to prove - so this asks the questions that actually matter about an arbitrary path. Every one
// of them matters because this operation DELETES what a previous export left in whatever folder it is handed.
static FString RefuseChosenDestination(const FString& OutDir)
{
	// A relative path resolves against the process working directory - the engine binary folder - which is never what
	// the user meant and is impossible to explain after the fact.
	if (FPaths::IsRelative(OutDir))
	{
		return FString::Printf(TEXT("refusing - destination '%s' is a relative path. Give an absolute one. "
			"Nothing exported."), *OutDir);
	}

	// CONTENT DIRECTORIES, tested as folders on disk. The asset registry scans these, so a folder of interchange tables
	// inside one becomes something the editor tries to read as assets.
	// DELIBERATELY NOT TryConvertFilenameToLongPackageName, which was the first attempt and was WRONG IN THE WORST
	// DIRECTION: the engine mounts /Temp at the project's Saved/ directory, so that call answers TRUE for the whole of
	// Saved/ - including Saved/QuestExport, which is where exports are SUPPOSED to go. It refused the one destination
	// this operation exists to write to. Naming the directories says what is actually meant and cannot drift into
	// covering unrelated mounts.
	const FString ContentDirs[] =
	{
		FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir()),
		FPaths::ConvertRelativePathToFull(FPaths::EngineContentDir()),
		FPaths::ConvertRelativePathToFull(FPaths::ProjectPluginsDir()),
		FPaths::ConvertRelativePathToFull(FPaths::EnginePluginsDir()),
	};
	for (const FString& ContentDir : ContentDirs)
	{
		if (!ContentDir.IsEmpty() && FPaths::IsUnderDirectory(OutDir, ContentDir))
		{
			return FString::Printf(TEXT("refusing - '%s' is inside '%s', where the asset registry scans. Export data "
				"belongs outside the project's content. Choose a folder elsewhere. Nothing exported."),
				*OutDir,
				*ContentDir);
		}
	}

	FString NormRoot = QuestExport_RootDir();  FPaths::NormalizeDirectoryName(NormRoot);
	FString NormOut  = OutDir;                 FPaths::NormalizeDirectoryName(NormOut);

	// The export ROOT itself holds every questline's folder. Writing here would mix this export's files among them, and
	// the marker protocol keys ownership per folder - one folder, one export.
	if (NormOut == NormRoot)
	{
		return FString::Printf(TEXT("refusing - '%s' is the export root itself. A folder holds ONE export; writing here "
			"would mix this questline's files with every other export's. Choose a subfolder. Nothing exported."), *NormOut);
	}

	// A drive root has no parent, and is the shape a mistyped destination usually takes.
	if (FPaths::GetPath(NormOut).IsEmpty())
	{
		return FString::Printf(TEXT("refusing - '%s' has no parent directory. Nothing exported."), *NormOut);
	}

	return FString();
}

/**
 * Destination we do NOT own. Computes what a write would change and touches nothing - the mirror of what the import
 * direction does to a questline, for the same reason.
 */
static bool QuestExport_PlanRows(const FQuestExportRequest& Request, const FQuestDataBundle& Bundle, FQuestExportOutcome& Out)
{
	// A recipe is NOT optional in this direction. A canonical export writes our own vocabulary, which is meaningless
	// as a destination column set - without a mapping nothing says which of the table's fields our properties belong
	// in, and every row would refuse one column at a time. Say it once, up front.
	if (!Request.Mapping)
	{
		Out.Error = TEXT("refusing - writing into a Data Table needs a Mapping. Without one, nothing says which of "
			"the table's fields this questline's properties belong in. Choose one. Nothing planned.");
		return false;
	}

	UDataTable* Destination = Request.Endpoint.Table.LoadSynchronous();
	if (!Destination)
	{
		Out.Error = TEXT("refusing - the destination Data Table could not be loaded. Nothing planned.");
		return false;
	}

	PlanQuestRowsIntoTable(Bundle, *Destination, *Request.Mapping, Out.RowPlan);

	// Keyed by the QUESTLINE, not the table, even though the table is what would change. The broker holds one record
	// per questline and the panel finds by the asset it is open on, so a plan filed under the table would be a plan
	// nothing looks for. Direction on the plan is what says which way it points.
	Out.RowPlan.TargetAssetPath = Request.Graph->GetPathName();
	Out.bPlanned = true;
	return true;
}

bool QuestExport_BuildBundle(const FQuestExportRequest& Request, FQuestDataBundle& OutBundle, FQuestExportOutcome& Out)
{
	const UQuestlineGraph* Graph = Request.Graph;
	if (!Graph || !Graph->QuestlineEdGraph)
	{
		Out.Error = TEXT("no questline asset, or it has no authored graph.");
		return false;
	}

	const auto* Policy = &ISimpleQuestEditorModule::Get().GetTraversalPolicy();

	// Questline-self row: the asset's own authored fields (QuestlineID / DisplayName / Description / DisplayData /
	// ResettableReplay as columns; QuestlineRewards explodes through the instanced recursion into one reward-set row per
	// outcome, each carrying its referenced sets, with its inline rewards as child rows under it).
	// Keyed by the SANITIZED EffectiveID - the same segment form compiled tags use, so the export key aligns with
	// tag identity and stays interchange-safe (no spaces/punctuation in keys or folder names).
	const FString SelfKey = QuestExport_KeyFor(*Graph);	
	Out.ExportKey = SelfKey;

	// The key can come out EMPTY from input a designer can type: a whitespace-only QuestlineID is not IsEmpty(), so the
	// asset-name fallback never fires, and the sanitizer trims it to nothing. An empty segment appends only a separator,
	// so the destination would collapse to the export ROOT and scatter this export across every other questline's output.
	// Refuse rather than write somewhere unintended, and name the field to fix.
	if (SelfKey.IsEmpty())
	{
		Out.Error = FString::Printf(TEXT("'%s' has a QuestlineID that reduces to an empty export key (raw value: '%s'). "
			"Give it at least one letter, digit or underscore - or clear the field entirely to fall back to the asset "
			"name. Nothing exported."),
			*Graph->GetPathName(),
			*Graph->GetEffectiveID());
		return false;
	}

	CollectQuestEntityRow(Graph, SelfKey, {}, OutBundle);
	CollectQuestGraphBundle(Graph->QuestlineEdGraph, TEXT("root"), *Policy, OutBundle);

	// Optional studio-shape restatement. Absent = canonical export (our vocabulary), byte-identical to before.
	if (Request.Mapping)
	{
		TMap<FString, FString> SourceKeyByGuid;
		TMap<FString, const UQuestlineNodeBase*> NodeByGuid;
		CollectQuestNodeIdentity(Graph->QuestlineEdGraph, SourceKeyByGuid, NodeByGuid);
		QuestBundle_ApplyReverseMapping(OutBundle, *Request.Mapping, SourceKeyByGuid, NodeByGuid, Out.Warnings);
	}

	return true;
}

bool QuestExport_Run(const FQuestExportRequest& Request, FQuestExportOutcome& Out)
{
	FQuestDataBundle Bundle;
	if (!QuestExport_BuildBundle(Request, Bundle, Out))
	{
		return false;
	}

	// Re-bound for the folder half below, which reads both. BuildBundle has already validated the graph and stamped
	// Out.ExportKey, so these are restatements rather than a second derivation.
	const UQuestlineGraph* Graph = Request.Graph;
	const FString& SelfKey = Out.ExportKey;

	// THE DISPATCH. Everything above this line is what both destinations need; everything below it is about folders,
	// ownership markers and staged replacement, which a table has no use for. A studio's table is not a lesser export -
	// it is the other verb, and it returns here rather than falling through machinery that does not apply to it.
	if (Request.Endpoint.Kind == EQuestEndpointKind::DataTable)
	{
		const bool bPlanOk = QuestExport_PlanRows(Request, Bundle, Out);
		// Moved rather than copied, and only on success - a refused plan has nothing worth carrying.
		if (bPlanOk) { Out.PlannedBundle = MoveTemp(Bundle); }
		return bPlanOk;
	}

	// WHERE. An endpoint naming no folder falls back to the derivation, which is what keeps the console, the round-trip
	// harness and the fixture chain writing exactly where they always did.
	const bool bDerived = Request.Endpoint.Folder.IsEmpty();
	const FString OutDir = bDerived
		? QuestExport_FolderForKey(SelfKey)
		: FPaths::ConvertRelativePathToFull(Request.Endpoint.Folder);
	// Set BEFORE the guards, so a caller reporting a refusal can still name where it would have gone.
	Out.OutDir = OutDir;
	Out.bDestinationDerived = bDerived;

	if (bDerived)
	{
		// Prove containment structurally instead of trusting the string that produced it - a DERIVED destination must be
		// exactly one level below the export root. This guard polices the DERIVATION and has nothing to say about a path
		// the user typed, which is precisely why it no longer runs for one.
		const FString ExportRoot = QuestExport_RootDir();
		FString NormRoot = ExportRoot;  FPaths::NormalizeDirectoryName(NormRoot);
		FString NormOut  = OutDir;      FPaths::NormalizeDirectoryName(NormOut);
		if (NormOut == NormRoot || FPaths::GetPath(NormOut) != NormRoot)
		{
			Out.Error = FString::Printf(TEXT("refusing - destination '%s' is not a direct child of the export root '%s' "
				"(export key '%s'). Nothing exported."),
				*NormOut,
				*NormRoot,
				*SelfKey);
			return false;
		}
	}
	else
	{
		const FString Refusal = RefuseChosenDestination(OutDir);
		if (!Refusal.IsEmpty())
		{
			Out.Error = Refusal;
			return false;
		}
	}

	// Resolved from a NAME rather than handed in as a provider, so a caller never holds one - the console reads it from
	// --format, the toolbar from a combo, and neither has to know the registry exists.
	const TUniquePtr<ISimpleQuestDataFormat> Format = FQuestDataFormatRegistry::Get().Create(Request.Endpoint.FormatName);
	if (!Format)
	{
		Out.Error = FString::Printf(TEXT("no data format named '%s' is registered. Registered: %s. Nothing exported."),
			*Request.Endpoint.FormatName,
			*FString::Join(FQuestDataFormatRegistry::Get().GetRegisteredNames(), TEXT(", ")));
		return false;
	}

	// OWNERSHIP - never replace a folder we didn't write. Path-independent by design, which is what lets it serve a
	// DERIVED and a CHOSEN destination alike: it reads the marker, never the path. It survives a NAME COLLISION (two
	// questline IDs sanitizing to one folder) and equally a mistyped destination pointed at someone else's data.
	FQuestExportTransaction Publication(OutDir);
	if (!Publication.Open(Out.Error)) return false;
	FQuestExportMarker Previous;
	const bool bHadMarker = ReadQuestExportMarker(OutDir, Previous);
	const TArray<FString> Existing = QuestExportFilesIn(OutDir);
	if (Existing.Num() > 0 && !bHadMarker)
	{
		// The advice must match how the destination was DECIDED. "Give this questline a different QuestlineID" is
		// correct when the folder was derived from that ID, and actively misleading when the user typed the path.
		Out.Error = FString::Printf(TEXT("refusing - '%s' already holds %d file(s) and carries no SimpleQuest export "
			"marker, so an export did not write it. Exporting would replace its contents. %s Nothing written."),
			*OutDir,
			Existing.Num(),
			bDerived
				? TEXT("Move or delete that folder, or give this questline a different QuestlineID.")
				: TEXT("Choose a different destination, or move or delete that folder."));
		return false;
	}

	// A marker that DISCLAIMS ownership is a folder describing itself for readers without offering itself for replacement -
	// a studio's own corpus saying what it is. Same outcome as no marker at all, but a different reason, and different
	// advice: deleting the marker is exactly the wrong fix here, since the marker is the thing making the folder readable.
	if (bHadMarker && (Previous.SourceAsset.IsEmpty() || Previous.Format.IsEmpty()))
	{
		Out.Error = TEXT("Cannot confirm the owner and format of the existing export.");
		return false;
	}
	if (bHadMarker && !Previous.bOwned)
	{
		Out.Error = FString::Printf(TEXT("refusing - '%s' carries a marker declaring it is not export output (Owned=false). "
			"It is described for readers but is not ours to replace. Choose a different destination. Nothing written."),
			*OutDir);
		return false;
	}
	
	// The marker may predate the normalization below, and "same asset, other spelling" must not read as "different
	// questline". That refusal tells a designer to change their QuestlineID, which would be wrong.
	if (bHadMarker && !Previous.SourceAsset.IsEmpty()
		&& FSoftObjectPath(Previous.SourceAsset).GetAssetPathString() != Graph->GetPathName())
	{
		// Branches on bDerived for the same reason its neighbour above does, and it was missed when that one was fixed:
		// "their IDs reduce to the same folder name" is a statement about the DERIVATION, and simply untrue of a path
		// the user typed - as is the advice that follows from it.
		Out.Error = FString::Printf(TEXT("refusing - '%s' holds the export of a DIFFERENT questline ('%s'). %s "
			"Nothing written."),
			*OutDir,
			*Previous.SourceAsset,
			bDerived
				? TEXT("Their IDs reduce to the same folder name, so each would overwrite the other. Give one a "
					   "distinct QuestlineID.")
				: TEXT("Exporting here would replace that questline's data. Choose a different destination."));
		return false;
	}

	// A folder holds ONE export, and its format is part of what it holds - re-exporting the same questline in a
	// different format does not update this folder, it CONVERTS it, deleting every file the previous format wrote.
	// The marker has always recorded the format; this is the guard finally reading it. Refused rather than prompted,
	// for the same reason as the two above: an export that silently replaces a folder's contents is the failure this
	// whole marker protocol exists to prevent, and "same questline" does not make the replacement harmless.
	if (bHadMarker && !Previous.Format.IsEmpty() && !Previous.Format.Equals(Format->FormatName(), ESearchCase::IgnoreCase))
	{
		Out.Error = FString::Printf(TEXT("refusing - '%s' holds a %s export of this questline and you asked for %s. "
			"Exporting would delete the %s files and replace them. Export to a different folder, or delete this one "
			"first. Nothing written."),
			*OutDir,
			*Previous.Format,
			*Format->FormatName(),
			*Previous.Format);
		return false;
	}

	TMap<FString, FString> BundleFiles;
	if (!Format->WriteBundle(Bundle, BundleFiles))
	{
		Out.Error = TEXT("The provider failed to serialize the bundle.");
		return false;
	}
	FQuestExportMarker Marker;
	Marker.Format = Format->FormatName();
	Marker.SourceAsset = Graph->GetPathName();
	Marker.Mapping = Request.Mapping ? Request.Mapping->GetPathName() : FString();
	Marker.bOwned = true;
	int32 Removed = 0;
	if (!Publication.Publish(BundleFiles, Previous, Marker, Removed, Out.Error)) return false;

	int32 RowTotal = 0;
	for (const TPair<FString, FQuestDataTable>& TablePair : Bundle.TablesByType)
	{
		RowTotal += TablePair.Value.Rows.Num();
	}
	Out.EntityRows     = RowTotal;
	Out.TypeCount      = Bundle.TablesByType.Num();
	Out.EdgeCount      = Bundle.Edges.Num();
	Out.KnotsCollapsed = Bundle.KnotsCollapsed;
	Out.FilesWritten   = Marker.Files.Num();
	Out.FilesRemoved   = Removed;
	Out.bExported      = true;
	return true;
}


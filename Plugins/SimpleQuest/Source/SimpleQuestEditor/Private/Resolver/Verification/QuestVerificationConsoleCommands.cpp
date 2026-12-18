// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

// The verification tier's console surface: dump a compiled model, run the full round-trip loop, or re-run just the
// comparators against artifacts already on disk. All three are read-only with respect to the questlines they judge -
// RoundTrip writes a reconstructed copy, but only ever under the destination package the caller names.

#include "Resolver/QuestGraphStaging.h"
#include "CoreMinimal.h"
#include "ISimpleQuestEditorModule.h"
#include "Resolver/QuestImportOperations.h"
#include "Resolver/QuestExportOperations.h"
#include "Engine/Engine.h"
#include "Graph/QuestGraphArrange.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Quests/QuestlineGraph.h"
#include "Resolver/ISimpleQuestDataFormat.h"
#include "Resolver/QuestMappingSource.h"
#include "Resolver/QuestPlanBroker.h"
#include "Resolver/Verification/QuestCompiledModelDump.h"
#include "Resolver/Verification/QuestRoundTripOracle.h"
#include "Resolver/Verification/QuestVerificationPaths.h"
#include "SimpleQuestLog.h"
#include "UObject/UObjectGlobals.h"
#include "Utilities/QuestlineGraphCompiler.h"
#include "Utilities/SimpleQuestEditorUtils.h"

namespace
{
	void DumpCompiledCmd(const TArray<FString>& Args)
	{
		if (Args.Num() < 1)
		{
			UE_LOG(LogSimpleQuestResolver, Warning, TEXT("DumpCompiled: usage 'SimpleQuest.DumpCompiled <QuestlineAssetPath>'."));
			return;
		}
		const UQuestlineGraph* Graph = LoadObject<UQuestlineGraph>(nullptr, *Args[0]);
		if (!Graph)
		{
			UE_LOG(LogSimpleQuestResolver, Warning, TEXT("DumpCompiled: couldn't load questline asset '%s'."), *Args[0]);
			return;
		}

		int32 NodeCount = 0;
		const TArray<FString> Lines = RenderQuestCompiledModel(*Graph, NodeCount);

		IFileManager::Get().MakeDirectory(*QuestExport_RootDir(), true);
		const FString QLID = FSimpleQuestEditorUtilities::SanitizeQuestlineTagSegment(Graph->GetEffectiveID());
		const FString OutPath = QuestCompiledDumpPathFor(QLID);
		if (FFileHelper::SaveStringToFile(FString::Join(Lines, TEXT("\n")), *OutPath))
		{
			UE_LOG(LogSimpleQuestResolver, Log, TEXT("DumpCompiled: '%s' — %d line(s), %d node(s). Wrote '%s'."),
				*QLID, Lines.Num(), NodeCount, *OutPath);
		}
		else
		{
			UE_LOG(LogSimpleQuestResolver, Warning, TEXT("DumpCompiled: failed to write '%s'."), *OutPath);
		}
	}

	void RoundTripCmd(const TArray<FString>& Args, FOutputDevice& Output)
	{
		if (Args.Num() < 2)
		{
			UE_LOG(LogSimpleQuestResolver, Warning, TEXT("RoundTrip: usage 'SimpleQuest.RoundTrip <QuestlineAssetPath> <DestPackagePath>'."));
			return;
		}
		const FString AssetPath = Args[0];
		const TUniquePtr<ISimpleQuestDataFormat> Format = MakeQuestDataFormat(Args, TEXT("RoundTrip"));
	if (!Format) return;
	const TStrongObjectPtr<UQuestlineGraph> Author(LoadObject<UQuestlineGraph>(nullptr, *AssetPath));
	if (!Author) { UE_LOG(LogSimpleQuestResolver, Error, TEXT("RoundTrip: asset not found %s"), *AssetPath); return; }
	const auto Src = QuestGraphStaging::Copy(*Author);
	const auto Compiler = ISimpleQuestEditorModule::Get().CreateCompiler();
	if (!Src || !Compiler->CompileForVerification(*Src, *Author))
	{
		UE_LOG(LogSimpleQuestResolver, Error, TEXT("RoundTrip: cannot compile '%s'."), *AssetPath);
		return;
	}
	const FString OriginalID = FSimpleQuestEditorUtilities::SanitizeQuestlineTagSegment(Src->GetEffectiveID());
	const FString Run = FGuid::NewGuid().ToString();
	const FString Root = QuestExport_RootDir() / TEXT("Verification") / Run;
	const FString SrcFolder = Root / TEXT("source"), RtFolder = Root / TEXT("copy");
	const FString SrcDump = Root / TEXT("source.tsv"), RtDump = Root / TEXT("copy.tsv");
	FString Error;
	auto Export = [&](UQuestlineGraph* Graph, const FString& Folder, const FString& Dump)
	{
		FQuestExportRequest Request;
		Request.Graph = Graph;
		Request.Endpoint.Folder = Folder;
		Request.Endpoint.FormatName = Format->FormatName();
		FQuestExportOutcome Outcome;
		if (!QuestExport_Run(Request, Outcome) || !Outcome.bExported) { Error = Outcome.Error; return false; }
		int32 Count = 0;
		if (!FFileHelper::SaveStringToFile(FString::Join(RenderQuestCompiledModel(*Graph, Count), TEXT("\n")), *Dump))
		{
			Error = TEXT("Cannot write ") + Dump;
			return false;
		}
		return true;
	};

	FQuestDataEndpoint Input;
	Input.Folder = SrcFolder;
	Input.FormatName = Format->FormatName();
	FQuestDataBundle Bundle;
	TMap<FString, const FQuestDataRow*> Rows;
	TSet<FString> Keys;
	TArray<FString> Warnings;
	FQuestCreateOutcome Copy;
	if (!Export(Src.Get(), SrcFolder, SrcDump) ||
		!QuestImport_ReadAndValidate(Input, nullptr, Bundle, Rows, Keys, Warnings, Error) ||
		!QuestImport_CreateFromBundle(Bundle, Rows, TEXT("/Temp/Verification_") + Run, TEXT(""), Copy, Warnings, Error, Author.Get()) ||
		!Copy.bCompiled || !Copy.Graph || !Export(Copy.Graph, RtFolder, RtDump))
	{
		UE_LOG(LogSimpleQuestResolver, Error, TEXT("RoundTrip %s ABORTED: %s"), *Run, *Error);
		return;
	}
	UE_LOG(LogSimpleQuestResolver, Log, TEXT("RoundTrip evidence: %s"), *Root);
	const int32 AuthoredMiss = CompareQuestExportFolders(SrcFolder, RtFolder, FString(), Format->FileExtension());
	const int32 CompiledMiss = CompareQuestCompiledDumps(SrcDump, RtDump, FString());
	const bool NamesOnly = Compiler->VerifiedByNameOnly() || Copy.bVerifiedByNameOnly;
	if (!FFileHelper::SaveStringToFile(NamesOnly ? TEXT("names") : TEXT("compiled"), *(Root / TEXT("scope.txt"))))
	{
		UE_LOG(LogSimpleQuestResolver, Error, TEXT("RoundTrip cannot persist verification scope for %s"), *Run);
		return;
	}
    Output.Logf(TEXT("==== RoundTrip '%s': authored %s (%d), %s %s (%d) ===="),
			*OriginalID,
			AuthoredMiss == 0 ? TEXT("PASS") : TEXT("FAIL"), AuthoredMiss,
            NamesOnly ? TEXT("named routes only (unregistered tags)") : TEXT("compiled"),
			CompiledMiss == 0 ? TEXT("PASS") : TEXT("FAIL"), CompiledMiss);
	}

	// Compare-only: run the comparators against artifacts ALREADY on disk, without re-export/re-import. This is the
	// harness's own smoke-test seam — regenerate ONLY the RT-side artifacts against a deliberately-corrupted _RT asset
	// (ExportQuestline + DumpCompiled on it), leave the src-side artifacts pristine from the last full RoundTrip, then
	// call this to confirm the REAL comparators (not a re-implementation) go red on the injected break. Because a full
	// RoundTrip re-imports and self-heals, corruption can only be observed through this no-regen compare path.
	// Args: <OriginalID> [--format=<name>] — the sanitized questline ID whose <ID>/<ID>_RT folders + <ID>_compiled_dump.tsv /
	// <ID>_RT_compiled_dump.tsv dumps live under Saved/QuestExport (i.e. the same stems a prior RoundTrip wrote). The
	// format names which files the folders hold, resolved exactly as RoundTrip resolved it when it wrote them.
	void RoundTripCompareCmd(const TArray<FString>& Args)
	{
		if (Args.Num() < 1)
		{
			UE_LOG(LogSimpleQuestResolver, Warning, TEXT("RoundTripCompare: usage 'SimpleQuest.RoundTripCompare <OriginalID> [--format=<name>]' "
				"(compares the on-disk <ID> vs <ID>_RT artifacts a prior RoundTrip left; no re-export/import)."));
			return;
		}
		const FString OriginalID = Args[0];
		const FString RtID       = OriginalID + GQuestRoundTripSuffix;

		// The two command names invite this: RoundTrip takes an ASSET PATH, RoundTripCompare takes the questline ID whose
		// artifacts a prior RoundTrip left on disk. Passing a path used to resolve to folders that never existed and
		// report a diff against nothing, which reads as a pipeline fault and is not one.
		if (OriginalID.Contains(TEXT("/")) || OriginalID.Contains(TEXT(".")))
		{
			UE_LOG(LogSimpleQuestResolver, Warning, TEXT("RoundTripCompare: '%s' looks like an asset path. This command takes "
				"the questline ID whose <ID> / <ID>_RT artifacts live under Saved/QuestExport - try 'SimpleQuest."
				"RoundTripCompare %s'. Nothing compared."), *OriginalID, *FPaths::GetBaseFilename(OriginalID));
			return;
		}

		const TUniquePtr<ISimpleQuestDataFormat> Format = MakeQuestDataFormat(Args, TEXT("RoundTripCompare"));
		if (!Format) return;

		FGuid RunId;
	if (FGuid::ParseExact(OriginalID, EGuidFormats::Digits, RunId))
	{
		const FString Root = QuestExport_RootDir() / TEXT("Verification") / OriginalID;
		const int32 Files = CompareQuestExportFolders(Root / TEXT("source"), Root / TEXT("copy"), FString(), Format->FileExtension());
		const int32 Dumps = CompareQuestCompiledDumps(Root / TEXT("source.tsv"), Root / TEXT("copy.tsv"), FString());
		FString Scope;
		FFileHelper::LoadFileToString(Scope, *(Root / TEXT("scope.txt")));
		UE_LOG(LogSimpleQuestResolver, Log, TEXT("RoundTripCompare %s: authored %d %s %d"), *OriginalID, Files,
			Scope == TEXT("compiled") ? TEXT("compiled") : TEXT("named routes only"), Dumps);
		return;
	}
	const int32 AuthoredMiss = CompareQuestExportFolders(QuestExport_FolderForKey(OriginalID), QuestExport_FolderForKey(RtID), OriginalID, Format->FileExtension());
		const int32 CompiledMiss = CompareQuestCompiledDumps(QuestCompiledDumpPathFor(OriginalID), QuestCompiledDumpPathFor(RtID), OriginalID);
		UE_LOG(LogSimpleQuestResolver, Log, TEXT("==== RoundTripCompare '%s': authored %s (%d), compiled %s (%d) ===="),
			*OriginalID,
			AuthoredMiss == 0 ? TEXT("PASS") : TEXT("FAIL"), AuthoredMiss,
			CompiledMiss == 0 ? TEXT("PASS") : TEXT("FAIL"), CompiledMiss);
	}
	
	static void LogGraphRanksCmd(const TArray<FString>& Args)
	{
		if (Args.Num() < 1)
		{
			UE_LOG(LogSimpleQuestResolver, Warning, TEXT("LogGraphRanks: usage 'SimpleQuest.LogGraphRanks <QuestlineAssetPath>'."));
			return;
		}
		const UQuestlineGraph* Graph = LoadObject<UQuestlineGraph>(nullptr, *Args[0]);
		if (!Graph || !Graph->QuestlineEdGraph)
		{
			UE_LOG(LogSimpleQuestResolver, Warning, TEXT("LogGraphRanks: couldn't load '%s'."), *Args[0]);
			return;
		}

		TArray<FQuestNodeRank> Ranks;
		RankQuestGraphNodes(*Graph->QuestlineEdGraph, Ranks);

		UE_LOG(LogSimpleQuestResolver, Log, TEXT("LogGraphRanks: '%s' - %d ranked node(s)."), *Args[0], Ranks.Num());
		for (const FQuestNodeRank& R : Ranks)
		{
			UE_LOG(LogSimpleQuestResolver, Log, TEXT("  rank %2d  %-40s  %s"),
				R.Rank,
				*R.Node->GetNodeTitle(ENodeTitleType::ListView).ToString(),
				*R.OrderKey);
		}
	}

	static void ArrangeGraphCmd(const TArray<FString>& Args)
	{
		if (Args.Num() < 1)
		{
			UE_LOG(LogSimpleQuestResolver, Warning, TEXT("ArrangeGraph: usage 'SimpleQuest.ArrangeGraph <QuestlineAssetPath>'."));
			return;
		}
		UQuestlineGraph* Graph = LoadObject<UQuestlineGraph>(nullptr, *Args[0]);
		if (!Graph || !Graph->QuestlineEdGraph)
		{
			UE_LOG(LogSimpleQuestResolver, Warning, TEXT("ArrangeGraph: couldn't load '%s'."), *Args[0]);
			return;
		}

		FScopedTransaction Transaction(NSLOCTEXT("SimpleQuest", "ArrangeGraph", "Arrange questline graph"));
		const int32 Moved = ArrangeQuestGraph(*Graph->QuestlineEdGraph, /*bRecurseIntoContainers*/ true);
		if (Moved > 0) { Graph->MarkPackageDirty(); }

		UE_LOG(LogSimpleQuestResolver, Log, TEXT("ArrangeGraph: '%s' - %d node(s) moved."), *Args[0], Moved);
	}
}

static FAutoConsoleCommand GDumpCompiledCmd(
	TEXT("SimpleQuest.DumpCompiled"),
	TEXT("Dump a questline's COMPILED model as deterministic text (per-node reflection dump, sets/maps sorted, prereq "
		"combinator children order-normalized) to Saved/QuestExport/<QuestlineID>_compiled_dump.tsv. Two dumps diff "
		"clean iff the questlines compile to identical behaviour. Arg: the questline asset path."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&DumpCompiledCmd));

static FAutoConsoleCommand GRoundTripCmd(
	TEXT("SimpleQuest.RoundTrip"),
	TEXT("Full round-trip check on a questline — export, import (_RT), dump both, then report two diffs: AUTHORED "
		"(the export folders) and COMPILED (the compiled-model dumps), each _RT-normalized. A questline that survives "
		"the cycle intact reports 0 for both. Args: <QuestlineAssetPath> <DestPackagePath> [--format=<name>]."),
	FConsoleCommandWithArgsAndOutputDeviceDelegate::CreateStatic(&RoundTripCmd));

static FAutoConsoleCommand GRoundTripCompareCmd(
	TEXT("SimpleQuest.RoundTripCompare"),
	TEXT("Smoke-test seam: run both comparators against the <ID> vs <ID>_RT artifacts a prior RoundTrip left on disk, "
		"WITHOUT re-export/import. Corrupt the _RT asset, re-run ExportQuestline+DumpCompiled on it, then this — the "
		"real comparators should go red on the injected break. Args: <OriginalID> [--format=<name>]."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&RoundTripCompareCmd));

static FAutoConsoleCommand GLogGraphRanksCmd(
	TEXT("SimpleQuest.LogGraphRanks"),
	TEXT("Log the layered rank of every node in a questline's root graph. Computes only - moves nothing."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&LogGraphRanksCmd));

static FAutoConsoleCommand GArrangeGraphCmd(
	TEXT("SimpleQuest.ArrangeGraph"),
	TEXT("Lay out a questline's graph left-to-right by rank, including every container's inner graph. Undoable."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&ArrangeGraphCmd));


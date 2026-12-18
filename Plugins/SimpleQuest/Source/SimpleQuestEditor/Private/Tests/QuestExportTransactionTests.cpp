// SPDX-License-Identifier: MIT
#if WITH_DEV_AUTOMATION_TESTS
#include "Graph/QuestlineGraphSchema.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/StringOutputDevice.h"
#include "Misc/ScopeExit.h"
#include "Resolver/QuestExportTransaction.h"
#include "Resolver/QuestDataFormatIO.h"
#include "Quests/QuestlineGraph.h"
#include "Resolver/QuestExportOperations.h"
#include "Resolver/QuestExportOutput.h"
#include "Resolver/Verification/QuestRoundTripOracle.h"

class FQuestExportTransactionContract : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Format);
};

bool FQuestExportTransactionContract::RunVariant(const FString& Format)
{
    const FString Root = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Automation") / FGuid::NewGuid().ToString());
    IFileManager& Files = IFileManager::Get();
    if (!Files.MakeDirectory(*Root, true)) return false;
    ON_SCOPE_EXIT { Files.DeleteDirectory(*Root, false, true); };
    UQuestlineGraph* Graph = NewObject<UQuestlineGraph>();
    Graph->SetQuestlineID(TEXT("Fixture"));
    Graph->QuestlineEdGraph = NewObject<UEdGraph>(Graph);
    Graph->QuestlineEdGraph->Schema = UQuestlineGraphSchema::StaticClass();
    Graph->QuestlineEdGraph->GetSchema()->CreateDefaultNodesForGraph(*Graph->QuestlineEdGraph);
    FQuestExportRequest Request;
    Request.Graph = Graph;
    Request.Endpoint.FormatName = Format;
    const FString Dir = Root / TEXT("Bundle");
    Request.Endpoint.Folder = Dir;
    auto Write = [&](const FString& File, const FString& Value)
    {
        return Files.MakeDirectory(*FPaths::GetPath(File), true) && FFileHelper::SaveStringToFile(Value, *File);
    };
    auto Export = [&]() { FQuestExportOutcome Out; return QuestExport_Run(Request, Out) && Out.bExported; };
    const FString Foreign = Dir + TEXT(".incoming/Author.txt");
    if (!Write(Foreign, TEXT("mine")) || !TestTrue(TEXT("Fresh export"), Export())) return false;
    TestTrue(TEXT("Sibling folder does not belong to this operation"), Files.FileExists(*Foreign));
    FQuestExportMarker Previous;
    if (!ReadQuestExportMarker(Dir, Previous) || !Previous.Files.Num()) return false;
    TestTrue(TEXT("Repeated export"), Export());
    for (int32 Scenario = 0; Scenario < 3; ++Scenario)
    {
        FQuestExportMarker ForeignOwner = Previous;
        if (Scenario == 0) ForeignOwner.bOwned = false;
        if (Scenario == 1) ForeignOwner.SourceAsset = TEXT("/Game/Foreign.Foreign");
        if (Scenario == 2) ForeignOwner.Format = TEXT("Other");
        if (!WriteQuestExportMarker(Dir, ForeignOwner)) return false;
        TestFalse(TEXT("Refuse different owner or format"), Export());
    }
    if (!WriteQuestExportMarker(Dir, Previous)) return false;
    TMap<FString,FString> Original;
    FString Error;
    if (!QuestDataFormatIO::ReadFilesFromFolder(Dir, Format.ToLower(), Original, Error)) return false;
    // T11. Inspect directory entries to distinguish spellings even on a case-insensitive host.
    {
        const FString Folder = Root / TEXT("CaseChange");
        const FString Lower = TEXT("chapter.") + Format.ToLower(), Upper = TEXT("Chapter.") + Format.ToLower();
        auto ExistsExactly = [&](const FString& Expected)
        {
            return QuestExportFilesIn(Folder).ContainsByPredicate([&](const FString& Name)
            {
                return Name.Equals(Expected, ESearchCase::CaseSensitive);
            });
        };
        FQuestExportMarker Prior = Previous;
        Prior.Files = { Lower };
        if (!Write(Folder / Lower, TEXT("original")) || !WriteQuestExportMarker(Folder, Prior)) return false;
        int32 Removed = 0;
        const TMap<FString, FString> NextFiles{{Upper, TEXT("new")}};
        for (int32 Stop : {0, 1, -1})
        {
            FQuestExportTransaction Writer(Folder);
            if (!TestTrue(TEXT("Reopen after interrupted rename"), Writer.Open(Error))) return false;
            FString Saved;
            TestTrue(TEXT("Rollback restores original spelling and contents"), ExistsExactly(Lower) && !ExistsExactly(Upper)
                && FFileHelper::LoadFileToString(Saved, *(Folder / Lower)) && Saved == TEXT("original"));
            FQuestExportMarker Next = Prior;
            Writer.Interrupt = [&](int32 Index)
            {
                if (Index == 0) TestFalse(TEXT("Retire the prior spelling before writing a different one"), ExistsExactly(Lower));
                return Index == Stop;
            };
            TestEqual(TEXT("Only uninterrupted rename succeeds"), Writer.Publish(NextFiles, Prior, Next, Removed, Error), Stop < 0);
        }
        FString Value;
        TestTrue(TEXT("A case change publishes exactly one new name"), !ExistsExactly(Lower) && ExistsExactly(Upper)
            && FFileHelper::LoadFileToString(Value, *(Folder / Upper)) && Value == TEXT("new"));
    }
    // A retired name can reappear before marker publication, even on a
    // case-insensitive volume. No timing assumptions about an external writer.
    for (bool SameBytes : {false, true})
    {
        const FString Folder = Root / (SameBytes ? TEXT("ReappearedSame") : TEXT("Reappeared"));
        const FString Name = TEXT("old.") + Format.ToLower();
        const FString External = SameBytes ? TEXT("original") : TEXT("mine");
        FQuestExportMarker Prior = Previous;
        Prior.Files = {Name};
        if (!Write(Folder / Name, TEXT("original")) || !WriteQuestExportMarker(Folder, Prior)) return false;
        {
            FQuestExportTransaction Writer(Folder);
            if (!Writer.Open(Error)) return false;
            FQuestExportMarker Next = Prior;
            int32 Removed = 0;
            Writer.Interrupt = [&](int32 Index)
            {
                if (Index == 1) TestTrue(TEXT("Recreate retired file"), Write(Folder / Name, External));
                return false;
            };
            TestFalse(TEXT("Reappearing file blocks publication"),
                Writer.Publish({{TEXT("other.") + Format.ToLower(), TEXT("new")}}, Prior, Next, Removed, Error));
            TestFalse(TEXT("Diagnostic names the conflict"), Error.IsEmpty());
        }
        FString Value;
        FQuestExportTransaction Retry(Folder);
        TestFalse(TEXT("Conflict remains detectable on reopen"), Retry.Open(Error));
        TestTrue(TEXT("Never replace the external copy"), FFileHelper::LoadFileToString(Value, *(Folder / Name)) && Value == External);
    }
    // T11. A different editor can create or edit the destination after staging.
    for (const bool Existing : {false, true})
    for (const bool SameBytes : {false, true})
    {
        const FString Folder = Root / (Existing ? TEXT("Edited") : TEXT("Created")) / (SameBytes ? TEXT("Same") : TEXT("Different"));
        const FString External = SameBytes ? TEXT("export") : TEXT("author edit");
        const FString Name = TEXT("shared.") + Format.ToLower();
        const FString Path = Folder / Name;
        FQuestExportMarker Prior = Previous;
        Prior.Files.Reset();
        if (Existing)
        {
            Prior.Files.Add(Name);
            if (!Write(Path, TEXT("original")) || !WriteQuestExportMarker(Folder, Prior)) return false;
        }
        {
            FQuestExportTransaction Writer(Folder);
            if (!Writer.Open(Error)) return false;
            FQuestExportMarker Next = Prior;
            Writer.Interrupt = [&](int32 Index)
            {
                if (Index == 0) TestTrue(TEXT("External write succeeded"), Write(Path, External));
                return Index == 1;
            };
            int32 Removed = 0;
            TestFalse(TEXT("Conflicting export cannot complete"), Writer.Publish({{Name, TEXT("export")}}, Prior, Next, Removed, Error));
        }
        FQuestExportTransaction Retry(Folder);
        FString Value;
        const FString Scenario = FString::Printf(TEXT("%s, %s bytes"), Existing ? TEXT("edited") : TEXT("created"),
            SameBytes ? TEXT("same") : TEXT("different"));
        TestFalse(Scenario + TEXT(": keep recovery evidence during conflict"), Retry.Open(Error));
        TestTrue(Scenario + TEXT(": a late author edit survives publication and recovery"),
            FFileHelper::LoadFileToString(Value, *Path) && Value.Equals(External, ESearchCase::CaseSensitive));
    }
    TMap<FString,FString> Changed = Original;
    Changed.Add(TEXT("added.") + Format.ToLower(), TEXT("added"));
    for (auto& Pair : Changed) Pair.Value += TEXT(" modified");
    // T06. The author's file shares the extension and directory, but is not part of the publication.
    const FString Extra = TEXT("Extra.") + Format.ToLower();
    if (!Write(Dir / Extra, TEXT("author"))) return false;
    Original.Add(Extra, TEXT("author"));
    const auto Full = Changed;
    for (bool Prune : {false, true})
    {
        if (Prune && Previous.Files.Num() < 2) continue;
        Changed = Full;
        if (Prune) Changed.Remove(Previous.Files.Last());
        for (int32 Stop : {0, 1, Changed.Num()})
        {
            {
                FQuestExportTransaction Transaction(Dir), Contender(Dir);
                if (!TestTrue(TEXT("Writable destination"), Transaction.Open(Error))) return false;
                TestFalse(TEXT("Concurrent publication refused"), Contender.Open(Error));
                Transaction.Interrupt = [Stop](int32 Index){ return Index == Stop; };
                int32 Removed = 0;
                FQuestExportMarker Marker = Previous;
                TestFalse(TEXT("Interrupted operation cannot succeed"), Transaction.Publish(Changed, Previous, Marker, Removed, Error));
            }
            const FString Edit = FString::Printf(TEXT("independent %d"), Stop);
            if (!Write(Dir / Extra, Edit)) return false;
            Original[Extra] = Edit;
            for (int32 Read = 0; Read != 2; ++Read)
            {
                TMap<FString,FString> Visible;
                TestTrue(TEXT("Prior owned image plus current independent file"), QuestDataFormatIO::ReadFilesFromFolder(
                    Dir, Format.ToLower(), Visible, Error) && Original.OrderIndependentCompareEqual(Visible));
            }
            // HQ-TX. Never erase a later edit, even if recovery would otherwise be possible.
            const FString JournalPath = Dir + TEXT(".quest-pending");
            const FString MarkerPath = Dir / GQuestExportMarkerName;
            const FString EditedPath = Stop == 1 ? MarkerPath : Dir / Previous.Files[0];
            TArray<uint8> BeforeEdit;
            if (!FFileHelper::LoadFileToArray(BeforeEdit, *EditedPath) ||
                !Write(EditedPath, Stop == 1 ? TEXT("Owned=false") : TEXT("edited after interruption"))) return false;
            auto Contents = [&]
            {
                TMap<FString, TArray<uint8>> Bytes;
                for (const auto& Name : QuestExportFilesIn(Dir))
                    FFileHelper::LoadFileToArray(Bytes.Add(Name), *(Dir / Name));
                return Bytes;
            };
            const auto AtConflict = Contents();
            TMap<FString,FString> Untrusted;
            TestFalse(TEXT("A read refuses conflicting recovery"), QuestDataFormatIO::ReadFilesFromFolder(
                Dir, Format.ToLower(), Untrusted, Error));
            {
                FQuestExportTransaction Writer(Dir);
                TestFalse(TEXT("A writer refuses conflicting recovery"), Writer.Open(Error));
            }
            if (!TestTrue(TEXT("No partial rollback before conflict detection"),
                !Error.IsEmpty() && Files.FileExists(*JournalPath) && AtConflict.OrderIndependentCompareEqual(Contents()))) return false;
            if (!FFileHelper::SaveArrayToFile(BeforeEdit, *EditedPath)) return false;
            TMap<FString,FString> Restored;
            TestTrue(TEXT("Reopen recovers complete previous set"), QuestDataFormatIO::ReadFilesFromFolder(
                Dir, Format.ToLower(), Restored, Error) && Original.OrderIndependentCompareEqual(Restored));
            TestTrue(TEXT("A read never consumes the journal"), Files.FileExists(*JournalPath));
            FQuestExportTransaction Writer(Dir);
            TestTrue(TEXT("Only the next writer performs recovery"), Writer.Open(Error) && !Files.FileExists(*JournalPath));
            FString Live;
            TestTrue(TEXT("Recovery preserves the independent edit"), FFileHelper::LoadFileToString(Live, *(Dir / Extra)) && Live == Edit);
        }
    }
    Changed = Full;
    // Even if a recovery copy is lost, recovery must not infer that the original never existed.
    {
        FQuestExportTransaction Interrupted(Dir);
        if (!Interrupted.Open(Error)) return false;
        Interrupted.Interrupt = [](int32){ return true; };
        FQuestExportMarker Marker = Previous;
        int32 Removed = 0;
        if (Interrupted.Publish(Changed, Previous, Marker, Removed, Error)) return false;
    }
    FString Token;
    const FString Journal = Dir + TEXT(".quest-pending");
    if (!FFileHelper::LoadFileToString(Token, *Journal)) return false;
    const FString Backup = (Dir + TEXT(".quest-") + Token) / TEXT("before") / Previous.Files[0];
    const FString PutAside = Root / TEXT("Held");
    if (!Files.Move(*PutAside, *Backup)) return false;
    {
        FQuestExportTransaction Reopen(Dir);
        TestFalse(TEXT("Incomplete recovery set must never be applied"), Reopen.Open(Error));
        TestTrue(TEXT("Source and journal remain intact"), Files.FileExists(*(Dir / Previous.Files[0])) &&
            Files.FileExists(*Journal) && !Error.IsEmpty());
    }
    if (!Files.FileExists(*Journal) || !Files.Move(*Backup, *PutAside)) return false;
    TMap<FString, FString> Complete;
    if (!TestTrue(TEXT("Once restored the full backup is usable"), QuestDataFormatIO::ReadFilesFromFolder(
        Dir, Format.ToLower(), Complete, Error) && Original.OrderIndependentCompareEqual(Complete))) return false;
    {
        FQuestExportTransaction Writer(Dir);
        if (!Writer.Open(Error)) return false;
    }
    const FString Collision = Dir / Previous.Files.Pop();
    if (!WriteQuestExportMarker(Dir, Previous) || !Write(Collision, TEXT("keep"))) return false;
    TestFalse(TEXT("Refuse to replace a file outside the owned list"), Export());
    FString Content;
    TestTrue(TEXT("Author file intact"), FFileHelper::LoadFileToString(Content, *Collision) && Content == TEXT("keep"));
    const FString Extension = Format.ToLower();
    const FString DataFile = TEXT("text.") + Extension;
    if (!Write(Root / TEXT("A") / DataFile, TEXT("Box_RT")) ||
        !Write(Root / TEXT("B") / DataFile, TEXT("Box"))) return false;
    TestEqual(TEXT("Round trip must see changed author text"), CompareQuestExportFolders(
        Root / TEXT("A"), Root / TEXT("B"), TEXT("Fixture"), Extension), 1);
    return true;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestExportTransactionContract_JSON, FQuestExportTransactionContract, "SimpleQuest.Resolver.Publication.JSON", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FQuestExportTransactionContract_JSON::RunTest(const FString&)
{
	return RunVariant(TEXT("JSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestExportTransactionContract_TSV, FQuestExportTransactionContract, "SimpleQuest.Resolver.Publication.TSV", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FQuestExportTransactionContract_TSV::RunTest(const FString&)
{
	return RunVariant(TEXT("TSV"));
}

class FQuestVerificationRoundTrip : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Format);
};

bool FQuestVerificationRoundTrip::RunVariant(const FString& Format)
{
    const TCHAR* Path = TEXT("/SimpleQuest/QuickStart/Chapters/01_BasicTrigger/QL_Ch1_BasicTrigger.QL_Ch1_BasicTrigger");
    const auto* Author = LoadObject<UQuestlineGraph>(nullptr, Path);
    if (!TestNotNull(TEXT("Demo graph is installed"), Author)) return false;
    const bool WasDirty = Author->GetOutermost()->IsDirty();
    const auto Before = Author->GetCompiledNodes();
    const FString Command = FString::Printf(TEXT("SimpleQuest.RoundTrip %s /Temp/Verification --format=%s"), Path, *Format);
    FStringOutputDevice Report;
    TestTrue(TEXT("Registered command executed"), IConsoleManager::Get().ProcessUserConsoleInput(*Command, Report, nullptr));
    TestTrue(TEXT("Both comparisons succeeded during this invocation"), Report.Contains(TEXT("authored PASS (0), compiled PASS (0)")));
    TestEqual(TEXT("Authored package did not change"), Author->GetOutermost()->IsDirty(), WasDirty);
    TestTrue(TEXT("Compiled instances were not replaced"), Before.OrderIndependentCompareEqual(Author->GetCompiledNodes()));
    return !HasAnyErrors();
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestVerificationRoundTrip_JSON, FQuestVerificationRoundTrip, "SimpleQuest.Resolver.Verification.JSON", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FQuestVerificationRoundTrip_JSON::RunTest(const FString&)
{
	return RunVariant(TEXT("JSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestVerificationRoundTrip_TSV, FQuestVerificationRoundTrip, "SimpleQuest.Resolver.Verification.TSV", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FQuestVerificationRoundTrip_TSV::RunTest(const FString&)
{
	return RunVariant(TEXT("TSV"));
}

#endif

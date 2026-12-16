// SPDX-License-Identifier: MIT
#include "Resolver/QuestExportTransaction.h"
#include "Resolver/QuestDataFormatIO.h"
#include "Resolver/QuestExportOutput.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"

namespace QuestPublication
{
    FCriticalSection Guard;
    TSet<FString> Held;
    bool ValidName(const FString& Name)
    {
        return !Name.IsEmpty() && FPaths::ValidatePath(Name) && Name == FPaths::GetCleanFilename(Name)
            && !Name.Equals(GQuestExportMarkerName, ESearchCase::IgnoreCase)
            && !Name.Contains(TEXT(":")) && !Name.EndsWith(TEXT(".")) && Name == Name.TrimStartAndEnd();
    }

    // Validate both images, including the marker. Staging does not prove a write took place.
    bool DescribeBackup(const FString& Work, const FString& Token, FString& Out)
    {
        Out = Token;
        for (const TCHAR* Image : {TEXT("before"), TEXT("next")})
        {
            const FString Dir = Work / Image;
            auto Files = QuestExportFilesIn(Dir);
            Files.Sort();
            for (const auto& Name : Files)
            {
                TArray<uint8> Bytes;
                if (!FFileHelper::LoadFileToArray(Bytes, *(Dir / Name))) return false;
                FSHAHash Hash;
                FSHA1::HashBuffer(Bytes.GetData(), Bytes.Num(), Hash.Hash);
                Out += FString::Printf(TEXT("\n%s %s/%s"), *Hash.ToString(), Image, *Name);
            }
        }
        return true;
    }

    bool MatchesImage(const FString& Path, const FString& Image)
    {
        auto& IO = IFileManager::Get();
        if (IO.DirectoryExists(*Path)) return false;
        const bool HasImage = IO.FileExists(*Image);
        if (!IO.FileExists(*Path)) return !HasImage;
        if (!HasImage) return false;
        TArray<uint8> Actual, Expected;
        return FFileHelper::LoadFileToArray(Actual, *Path) && FFileHelper::LoadFileToArray(Expected, *Image)
            && Actual == Expected;
    }

    // A live file may match the staged bytes even when an external writer got there first.
    // Record each successful operation in this transaction only. A missing or torn receipt
    // leaves the journal and live files intact instead of claiming the ambiguous change.
    bool Record(const FString& Receipts, const FString& Name)
    {
        return FFileHelper::SaveStringToFile(Name, *(Receipts / Name));
    }

    bool Recorded(const FString& Receipts, const FString& Name)
    {
        FString Written;
        return FFileHelper::LoadFileToString(Written, *(Receipts / Name))
            && Written.Equals(Name, ESearchCase::CaseSensitive);
    }

    bool Copy(const FString& From, const FString& To, bool bReplace = true)
    {
        return IFileManager::Get().Copy(*To, *From, bReplace, false, false) == COPY_OK;
    }
}

FQuestExportTransaction::FQuestExportTransaction(FString Folder)
    : Dir(FPaths::ConvertRelativePathToFull(Folder))
{
    FPaths::NormalizeDirectoryName(Dir);
    Journal = Dir + TEXT(".quest-pending");
    Key = TEXT("QuestPublication-") + FMD5::HashAnsiString(*Dir.ToLower());
}

bool FQuestExportTransaction::Acquire(FString& Error)
{
    {
        FScopeLock Lock(&QuestPublication::Guard);
        if (!QuestPublication::Held.Contains(Key))
        {
            Lease = MakeUnique<FSystemWideCriticalSection>(Key);
            if (Lease->IsValid())
            {
                QuestPublication::Held.Add(Key);
                bHeld = true;
            }
        }
    }
    if (!bHeld)
    {
        Error = TEXT("Export folder already in use: ") + Dir;
        return false;
    }
    Error.Reset();
    return true;
}

bool FQuestExportTransaction::OpenForRead(FReadView& View, FString& Error)
{
    FString Work;
    FChanges Changes;
    bWritable = false;
    if (!Acquire(Error) || !Inspect(Work, Changes, Error)) return false;
    View = {};
    View.MarkerFolder = Work.IsEmpty() ? Dir : Work / TEXT("before");
    // Only the journal's write set is virtualized. New files are hidden until commit,
    // removed files read from the backup, unrelated files come from the live folder.
    for (const auto& Pair : Changes)
    {
        const FString& Name = Pair.Value.Before;
        if (!Name.IsEmpty()) View.Paths.Add(Name, View.MarkerFolder / Name);
    }
    for (const auto& Name : QuestExportFilesIn(Dir))
        if (!Changes.Contains(Name.ToLower())) View.Paths.Add(Name, Dir / Name);
    return true;
}

bool FQuestExportTransaction::Open(FString& Error)
{
    bWritable = Acquire(Error) && RollBack(Error);
    return bWritable;
}

FQuestExportTransaction::~FQuestExportTransaction()
{
    if (bHeld)
    {
        FScopeLock Lock(&QuestPublication::Guard);
        Lease.Reset();
        QuestPublication::Held.Remove(Key);
    }
}

bool FQuestExportTransaction::IndexFiles(const TArray<FString>& Before, const TArray<FString>& Next,
    bool bHadMarker, FChanges& Changes, FString& Error) const
{
    auto Index = [&](const TArray<FString>& Files, FString FFileChange::* Field)
    {
        for (const FString& Name : Files)
        {
            auto& Slot = Changes.FindOrAdd(Name.ToLower()).*Field;
            if (!QuestPublication::ValidName(Name) || !Slot.IsEmpty() || IFileManager::Get().DirectoryExists(*(Dir / Name)))
            {
                Error = TEXT("Invalid or ambiguous export name: ") + Name;
                return false;
            }
            Slot = Name;
        }
        return true;
    };
    if (!Index(Before, &FFileChange::Before) || !Index(Next, &FFileChange::Next)) return false;
    if (IFileManager::Get().DirectoryExists(*(Dir / GQuestExportMarkerName))) return false;
    auto& Marker = Changes.Add(GQuestExportMarkerName);
    if (bHadMarker) Marker.Before = GQuestExportMarkerName;
    Marker.Next = GQuestExportMarkerName;
    for (const auto& Name : QuestExportFilesIn(Dir))
    {
        auto* Entry = Changes.Find(Name.ToLower());
        if (!Entry) continue;
        if (!Entry->Live.IsEmpty())
        {
            Error = TEXT("Conflicting export names: ") + Entry->Live + TEXT(", ") + Name;
            return false;
        }
        Entry->Live = Name;
    }
    return true;
}

FQuestExportTransaction::FFileChange::EState FQuestExportTransaction::FFileChange::Inspect(
    const FString& Dir, const FString& Work) const
{
    if (Live.IsEmpty())
    {
        const bool bRetired = ChangesName() && (Before.IsEmpty() || QuestPublication::Recorded(Work / TEXT("retired"), Before));
        return bRetired ? EState::Missing : EState::Conflict;
    }
    const auto Current = Dir / Live;
    if (Live.Equals(Before, ESearchCase::CaseSensitive) && QuestPublication::MatchesImage(Current, Work / TEXT("before") / Before))
    {
        // After retirement a byte-identical name can belong to another writer.
        if (ChangesName() && QuestPublication::Recorded(Work / TEXT("retired"), Before)
            && !QuestPublication::Recorded(Work / TEXT("restored"), Before)) return EState::Conflict;
        return EState::Original;
    }
    if (Live.Equals(Next, ESearchCase::CaseSensitive) && QuestPublication::Recorded(Work / TEXT("published"), Next)
        && QuestPublication::MatchesImage(Current, Work / TEXT("next") / Next))
        return EState::Staged;
    return EState::Conflict;
}

bool FQuestExportTransaction::Inspect(FString& Work, FChanges& Changes, FString& Error) const
{
    IFileManager& IO = IFileManager::Get();
    if (!IO.FileExists(*Journal)) return true;
    Error = TEXT("Incomplete publication. Keep journal and recovery copies at ") + Journal;
    FString Token;
    FGuid Id;
    if (!FFileHelper::LoadFileToString(Token, *Journal) || !FGuid::ParseExact(Token, EGuidFormats::Digits, Id)) return false;
    Work = Dir + TEXT(".quest-") + Token;
    const FString Before = Work / TEXT("before");
    FQuestExportMarker Next;
    if (!ReadQuestExportMarker(Work / TEXT("next"), Next) || !Next.bOwned ||
        !IO.DirectoryExists(*Before) || !IO.FileExists(*(Work / TEXT("ready")))) return false;
    // Replay from copies, never consume the only backup. Repeating this after
    // a second interruption has the same effect, including absent old files.
    FString Manifest, Observed;
    if (!FFileHelper::LoadFileToString(Manifest, *(Work / TEXT("ready"))) ||
        !QuestPublication::DescribeBackup(Work, Token, Observed) || !Observed.Equals(Manifest, ESearchCase::CaseSensitive)) return false;
    auto Prior = QuestExportFilesIn(Before);
    const bool bHadMarker = Prior.Remove(GQuestExportMarkerName) > 0;
    if (!IndexFiles(Prior, Next.Files, bHadMarker, Changes, Error)) return false;
    // No partial rollback when any live file conflicts with the journal.
    for (const auto& Pair : Changes)
    {
        if (Pair.Value.Inspect(Dir, Work) != FFileChange::EState::Conflict) continue;
        Error = TEXT("Recovery conflict at ") + (Dir / Pair.Key) + TEXT(". Keep the edits and the journal at ") + Journal;
        return false;
    }
    Error.Reset();
    return true;
}

bool FQuestExportTransaction::RollBack(FString& Error)
{
    FString Work;
    FChanges Changes;
    if (!Inspect(Work, Changes, Error)) return false;
    if (Work.IsEmpty()) return true;
    Error = TEXT("Recovery incomplete. Keep ") + Journal;
    auto& IO = IFileManager::Get();
    const FString Before = Work / TEXT("before");
    for (const auto& Pair : Changes)
    {
        const auto& File = Pair.Value;
        using EState = FFileChange::EState;
        const auto State = File.Inspect(Dir, Work);
        if (State == EState::Conflict) return false;
        if (State == EState::Original) continue;
        if (State == EState::Staged && File.ChangesName() && !IO.Delete(*(Dir / File.Live), true, false, true)) return false;
        if (!File.Before.IsEmpty())
        {
            if (!QuestPublication::Copy(Before / File.Before, Dir / File.Before, !File.ChangesName())) return false;
            if (File.ChangesName() && (!IO.MakeDirectory(*(Work / TEXT("restored")), true)
                || !QuestPublication::Record(Work / TEXT("restored"), File.Before))) return false;
        }
    }
    if (!IO.Delete(*Journal, true)) return false;
    IO.DeleteDirectory(*Work, false, true);
    Error.Reset();
    return true;
}

bool FQuestExportTransaction::Publish(const TMap<FString, FString>& Files, const FQuestExportMarker& Old,
    FQuestExportMarker& Next, int32& Removed, FString& Error)
{
    IFileManager& IO = IFileManager::Get();
    if (!bWritable || Files.IsEmpty() || !IO.MakeDirectory(*Dir, true))
    {
        Error = TEXT("Cannot prepare export to ") + Dir;
        return false;
    }
    bWritable = false; // Publishing consumes this one validated writer lease.
    Files.GetKeys(Next.Files);
    Next.Files.Sort();
    FChanges Changes;
    if (!IndexFiles(Old.Files, Next.Files, IO.FileExists(*(Dir / GQuestExportMarkerName)), Changes, Error)) return false;
    for (const auto& Pair : Changes)
    {
        const auto& File = Pair.Value;
        if (!File.Live.IsEmpty() && !File.Live.Equals(File.Before, ESearchCase::CaseSensitive))
        {
            Error = TEXT("Unowned export destination: ") + File.Live;
            return false;
        }
    }

    const FString Token = FGuid::NewGuid().ToString();
    const FString Work = Dir + TEXT(".quest-") + Token;
    const FString Before = Work / TEXT("before"), After = Work / TEXT("next");
    Error = TEXT("Cannot stage complete export or backup for ") + Dir;
    if (IO.DirectoryExists(*Work) || !IO.MakeDirectory(*Before, true)) return false;
    bool bPrepared = false;
    ON_SCOPE_EXIT { if (!bPrepared) IO.DeleteDirectory(*Work, false, true); };
    const FString Retired = Work / TEXT("retired"), Published = Work / TEXT("published");
    if (!IO.MakeDirectory(*Retired, true) || !IO.MakeDirectory(*Published, true)) return false;
    FString Why;
    if (!QuestDataFormatIO::WriteFilesToFolder(Files, After, Why) || !WriteQuestExportMarker(After, Next)) return false;
    for (const auto& Pair : Changes)
    {
        const FString& Name = Pair.Value.Live;
        if (Name.IsEmpty()) continue;
        const FString File = Dir / Name;
        if (IO.IsReadOnly(*File) || !QuestPublication::Copy(File, Before / Name)) return false;
    }
    const FString Ready = Work / TEXT("ready");
    FString Manifest;
    const FString Pending = Work / TEXT("pending");
    if (!QuestPublication::DescribeBackup(Work, Token, Manifest) ||
        !FFileHelper::SaveStringToFile(Manifest, *Ready) || !FFileHelper::SaveStringToFile(Token, *Pending) ||
        !IO.Move(*Journal, *Pending, false, false, false, true)) return false;
    bPrepared = true;
    auto Abort = [&]()
    {
        if (RollBack(Error)) Error = TEXT("Export failed. Previous files restored in ") + Dir;
        return false;
    };
    Removed = 0;
    for (const FString& Name : Old.Files)
    {
        const auto& File = Changes.FindChecked(Name.ToLower());
        if (File.Live.IsEmpty()) continue;
        if (File.ChangesName() && (File.Inspect(Dir, Work) != FFileChange::EState::Original ||
            !IO.Delete(*(Dir / Name), true) || !QuestPublication::Record(Retired, Name))) return Abort();
        ++Removed;
    }
    // The lease serializes exporters, not external writers. Re-index physical
    // names (including retired spellings) at both publication boundaries.
    auto VerifyImage = [&](bool WithMarker)
    {
        FChanges Current;
        const bool HadMarker = !Changes.FindChecked(GQuestExportMarkerName).Before.IsEmpty();
        if (!IndexFiles(Old.Files, Next.Files, HadMarker, Current, Error)) return false;
        for (const auto& Pair : Current)
        {
            const auto& File = Pair.Value;
            const bool PendingMarker = !WithMarker && Pair.Key == GQuestExportMarkerName;
            const auto& Expected = PendingMarker ? File.Before : File.Next;
            if (!File.Live.Equals(Expected, ESearchCase::CaseSensitive)
                || (!Expected.IsEmpty() && !QuestPublication::MatchesImage(Dir / Expected, (PendingMarker ? Before : After) / Expected)))
            {
                Error = TEXT("Publication conflict at ") + (Dir / Pair.Key) + TEXT(". Keep the journal at ") + Journal;
                return false;
            }
        }
        return true;
    };
    TArray<FString> Ordered = Next.Files;
    Ordered.Add(GQuestExportMarkerName);
    for (int32 Index = 0; Index < Ordered.Num(); ++Index)
    {
#if WITH_DEV_AUTOMATION_TESTS
        if (Interrupt && Interrupt(Index)) return false;
#endif
        const FString& Name = Ordered[Index];
        if (Name == GQuestExportMarkerName && !VerifyImage(false)) return false;
        const auto& File = Changes.FindChecked(Name.ToLower());
        // The exporter lease cannot exclude changes made by an external editor.
        const bool bReplace = !File.Live.IsEmpty() && !File.ChangesName();
        if (bReplace && File.Inspect(Dir, Work) != FFileChange::EState::Original) return Abort();
        if (!QuestPublication::Copy(After / Name, Dir / Name, bReplace) ||
            !QuestPublication::Record(Published, Name)) return Abort();
    }
    if (!VerifyImage(true)) return false;
    if (!IO.Delete(*Journal, true)) return Abort();
    bPrepared = false;
    Error.Reset();
    return true;
}

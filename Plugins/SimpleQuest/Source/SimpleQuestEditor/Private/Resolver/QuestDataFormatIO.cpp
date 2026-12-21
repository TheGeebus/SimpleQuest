// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Resolver/QuestDataFormatIO.h"

#include "HAL/FileManager.h"
#include "Resolver/QuestExportTransaction.h"
#include "Misc/Crc.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace QuestDataFormatIO
{
	bool WriteFilesToFolder(const TMap<FString, FString>& Files, const FString& DestFolder, FString& OutError)
	{
		OutError.Reset();
		if (DestFolder.IsEmpty())
		{
			OutError = TEXT("No destination folder given.");
			return false;
		}

		IFileManager::Get().MakeDirectory(*DestFolder, true);

		for (const TPair<FString, FString>& File : Files)
		{
			// A key with a separator would mean the format chose a layout outside the folder it was handed. Refuse it
			// rather than create directories a caller did not ask for.
			if (File.Key.Contains(TEXT("/")) || File.Key.Contains(TEXT("\\")))
			{
				OutError = FString::Printf(TEXT("File name '%s' contains a path separator; format keys must be bare file names."), *File.Key);
				return false;
			}

			const FString Path = DestFolder / File.Key;
			if (!FFileHelper::SaveStringToFile(File.Value, *Path))
			{
				OutError = FString::Printf(TEXT("Could not write '%s'."), *Path);
				return false;
			}
		}
		return true;
	}

	bool ReadFilesFromFolder(const FString& SrcFolder, const FString& Extension,
		TMap<FString, FString>& OutFiles, FString& OutError)
	{
		OutError.Reset();
		OutFiles.Reset();
		FQuestExportTransaction Publication(SrcFolder);
		FQuestExportTransaction::FReadView Source;
		if (!Publication.OpenForRead(Source, OutError)) return false;

		if (SrcFolder.IsEmpty() || !IFileManager::Get().DirectoryExists(*Source.MarkerFolder))
		{
			OutError = FString::Printf(TEXT("Source folder '%s' does not exist."), *SrcFolder);
			return false;
		}

		TMap<FString, FString> Contents;
		for (const auto& Pair : Source.Paths)
		{
			if (!FPaths::GetExtension(Pair.Key).Equals(Extension, ESearchCase::IgnoreCase)) continue;
			FString Text;
			if (!FFileHelper::LoadFileToString(Text, *Pair.Value))
			{
				OutError = FString::Printf(TEXT("Could not read '%s'."), *Pair.Value);
				return false;
			}
			Contents.Add(Pair.Key, MoveTemp(Text));
		}
		OutFiles = MoveTemp(Contents);
		return true;
	}
	
	uint32 FingerprintFiles(const TMap<FString, FString>& Files)
	{
		TArray<FString> Names;
		Files.GenerateKeyArray(Names);
		Names.Sort();

		uint32 Hash = 0;
		for (const FString& Name : Names)
		{
			// Name AND content both feed the hash: renaming a file changes what gets imported just as surely as
			// editing one does, and a fingerprint that only covered contents would miss it.
			Hash = HashCombine(Hash, FCrc::StrCrc32(*Name));
			Hash = HashCombine(Hash, FCrc::StrCrc32(*Files[Name]));
		}
		return Hash;
	}
}


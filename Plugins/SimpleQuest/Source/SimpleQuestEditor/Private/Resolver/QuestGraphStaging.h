// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT
#pragma once

#include "CoreGlobals.h"
#include "Quests/QuestlineGraph.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

namespace QuestGraphStaging
{
    // The plugin can project its own pin builders. An extension may explicitly
    // opt into the read-only layout contract, without opting into duplicate,
    // reconstruction, property notification or transaction callbacks.
    inline bool CanProjectPins(const UClass& Type)
    {
        return Type.GetOutermost()->GetFName() == TEXT("/Script/SimpleQuestEditor")
            || Type.HasMetaData(TEXT("QuestPreviewPins"));
    }

    /** A simulation needs the author's root, owned subobjects and stable identities.
     * External linked assets remain references and are read-only during verification. */
    inline TStrongObjectPtr<UQuestlineGraph> Copy(UQuestlineGraph& Author)
    {
        TGuardValue<ITransaction*> SuppressTransactions(GUndo, nullptr);
        UPackage* Stage = CreatePackage(*(TEXT("/Temp/QuestSource_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
        Stage->SetFlags(RF_Transient);
        // Run the normal post-load hooks to bind nested graph notifications. The copy
        // did not come from disk, so it must not run migrations that mint new asset IDs.
        FObjectDuplicationParameters Params(&Author, Stage);
        Params.DestName = Author.GetFName();
        Params.DuplicateMode = EDuplicateMode::PIE;
        Params.FlagMask &= ~(RF_Public | RF_Standalone | RF_Transactional | RF_WasLoaded);
        return TStrongObjectPtr<UQuestlineGraph>(Cast<UQuestlineGraph>(StaticDuplicateObjectEx(Params)));
    }
}

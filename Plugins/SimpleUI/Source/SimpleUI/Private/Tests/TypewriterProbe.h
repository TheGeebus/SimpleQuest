// SPDX-License-Identifier: MIT
#pragma once
#include "CoreMinimal.h"
#include "TypewriterProbe.generated.h"

UCLASS(Transient)
class UTypewriterProbe : public UObject
{
    GENERATED_BODY()
public:
    int32 Starts = 0, Ends = 0, Finals = 0;
    TFunction<void()> AtStart, AtChar, AtEnd;
    FString Trace;
    TArray<FString> Chunks;
    UFUNCTION() void Character(FString Added) { Chunks.Add(Added); Trace += TEXT("C"); if (AtChar) AtChar(); }
    UFUNCTION() void Start() { Trace += TEXT("S"); ++Starts; if (AtStart) AtStart(); }
    UFUNCTION() void End() { Trace += TEXT("E"); ++Ends; if (AtEnd) AtEnd(); }
    UFUNCTION() void Final() { Trace += TEXT("F"); ++Finals; }
};

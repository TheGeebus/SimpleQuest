#pragma once

#include "Utilities/QuestlineGraphCompiler.h"

enum class EQuestCompilationMode : uint8 { Edit, Save, Create };

/** A publication attempt for one package. Call Finish after the caller's optional package write. */
class FQuestCompilation final
{
public:
    FQuestCompilation(UQuestlineGraph& InGraph, EQuestCompilationMode Mode);
    void Finish(TOptional<bool> Saved = {});

    TUniquePtr<FQuestlineGraphCompiler> Compiler;
    bool bPublished = false;

private:
    UQuestlineGraph& Graph;
    EQuestCompilationMode Mode;
    bool bFinished = false;
};

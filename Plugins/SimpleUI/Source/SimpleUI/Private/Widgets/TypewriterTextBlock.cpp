// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Widgets/TypewriterTextBlock.h"
#include "Utilities/SimpleUILog.h"
#include "Engine/World.h"
#include "TimerManager.h"

UTypewriterTextBlock::UTypewriterTextBlock(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
}

bool UTypewriterTextBlock::Current(uint64 Expected) const
{
    return Generation == Expected && !Lines.IsEmpty() && IsValid(GetWorld())
        && !GetWorld()->bIsTearingDown && !HasAnyFlags(RF_BeginDestroyed);
}

void UTypewriterTextBlock::CancelTimer()
{
    if (auto* World = GetWorld()) World->GetTimerManager().ClearTimer(Timer);
    bIsPaused = false;
    PausedRemaining = 0;
}

void UTypewriterTextBlock::Schedule(float Seconds)
{
    const uint64 Expected = Generation;
    if (!Current(Expected) || bIsPaused) return;
    auto& Timers = GetWorld()->GetTimerManager();
    Timers.ClearTimer(Timer);
    auto Tick = FTimerDelegate::CreateWeakLambda(this, [this, Expected]
    {
        if (!Current(Expected) || bIsPaused) return;
        if (Phase == EPhase::Dwell) Advance();
        else if (Phase == EPhase::Revealing) Reveal(false);
    });
    if (Seconds <= 0) Timer = Timers.SetTimerForNextTick(Tick);
    else Timers.SetTimer(Timer, Tick, Seconds, false);
}

void UTypewriterTextBlock::Stop(bool bNotify)
{
    PendingLines.Reset();
    const bool bEnd = Phase == EPhase::Revealing;
    ++Generation;
    CancelTimer();
    Phase = EPhase::Idle;
    bDiscardAfterLine = false;
    if (bEnd && bNotify) OnDisplayTextEnd.Broadcast();
}

void UTypewriterTextBlock::EditQueue(bool bRestart, TFunctionRef<void(TArray<FLine>&)> Edit)
{
    if (!bRestart)
    {
        // Tail edits survive either outcome of an interrupted head change.
        Edit(Lines);
        if (PendingLines) Edit(*PendingLines);
        return;
    }

    const bool bEnd = Phase == EPhase::Revealing;
    Stop(false);
    if (bEnd)
    {
        // End observes the committed queue. A nested restart or clear discards the
        // proposal in Stop and acts on that same queue, including any tail edits.
        Edit(PendingLines.Emplace(Lines));
        OnDisplayTextEnd.Broadcast();
        if (!PendingLines) return;
        Lines = MoveTemp(*PendingLines);
        PendingLines.Reset();
    }
    else Edit(Lines);
    Start();
}

void UTypewriterTextBlock::QueueText(const FText& LineText, bool bInterrupt, bool bFlush)
{
    QueueTexts({LineText}, bInterrupt, bFlush);
}

void UTypewriterTextBlock::QueueTexts(const TArray<FText>& Texts, bool bInterrupt, bool bFlush)
{
    TArray<FLine> Added;
    for (const auto& LineText : Texts) if (!LineText.IsEmpty()) Added.Add({++NextId, LineText});
    if (Added.IsEmpty()) return;
    EditQueue(bFlush || bInterrupt || Lines.IsEmpty(), [&](TArray<FLine>& Queue)
    {
        if (bFlush || Queue.IsEmpty()) Queue = Added;
        else if (bInterrupt) Queue.Insert(Added, 0);
        else Queue.Append(Added);
    });
}

void UTypewriterTextBlock::Start(bool bInstant)
{
    if (Phase != EPhase::Idle || !Current(Generation)) return;
    PendingLines.Reset();
    const auto Expected = ++Generation;
    Phase = EPhase::Revealing;
    CharacterIndex = 0;
    FullString = Lines[0].Text.ToString();
    DisplayString.Reset();
    SetText(FText::GetEmpty());
    if (!Current(Expected)) return;
    OnDisplayTextStart.Broadcast();
    if (Current(Expected) && !bIsPaused) Reveal(bInstant);
}

void UTypewriterTextBlock::Reveal(bool bInstant)
{
    const auto Expected = Generation;
    if (!Current(Expected) || Phase != EPhase::Revealing) return;
    const float Delay = FMath::RandRange(FMath::Min(DisplayDelayMinMax.X, DisplayDelayMinMax.Y),
        FMath::Max(DisplayDelayMinMax.X, DisplayDelayMinMax.Y));
    const int32 StartIndex = CharacterIndex;
    if (!bUseTypewriterEffect || bInstant || Delay <= 0.f) CharacterIndex = FullString.Len();
    else if (CharacterIndex < FullString.Len())
    {
        ++CharacterIndex;
        if (bTreatConsecutiveSpacesAsOne && FullString[StartIndex] == TEXT(' '))
            while (CharacterIndex < FullString.Len() && FullString[CharacterIndex] == TEXT(' ')) ++CharacterIndex;
    }
    const bool bComplete = CharacterIndex == FullString.Len();
    DisplayString = FullString.Left(CharacterIndex);
    SetText(bComplete ? Lines[0].Text : FText::FromString(DisplayString));
    if (!Current(Expected)) return;
    // Arm the next tick before notifying observers. A pause or a delay edit in
    // OnCharAdded then owns the timer, including the very next character.
    if (!bComplete) Schedule(Delay);
    // A started reveal owes its final chunk even when subsequent lines are instant.
    if ((StartIndex > 0 || bUseTypewriterEffect) && CharacterIndex > StartIndex)
        OnCharAdded.Broadcast(FullString.Mid(StartIndex, CharacterIndex - StartIndex));
    if (!Current(Expected) || bIsPaused || Phase != EPhase::Revealing) return;
    if (!bComplete) return;
    Phase = EPhase::Dwell;
    // End observers may pause, replace or advance this line. They must see a complete phase.
    Schedule(NextTextDelay);
    OnDisplayTextEnd.Broadcast();
}

void UTypewriterTextBlock::Advance(bool bInstant)
{
    if (Lines.IsEmpty() || Phase == EPhase::Idle) return;
    const auto Expected = Generation;
    CancelTimer();
    if (Phase == EPhase::Revealing) Reveal(true);
    if (!Current(Expected) || Phase != EPhase::Dwell || bIsPaused) return;
    const bool Discard = bDiscardAfterLine;
    Stop(false);
    Lines.RemoveAt(0);
    if (Lines.IsEmpty())
    {
        if (!Discard) OnFinalDisplayDelayEnd.Broadcast();
        return;
    }
    if (!bInstant) Start();
}

void UTypewriterTextBlock::SkipToEndOfCurrentText()
{
    if (Phase != EPhase::Revealing) return;
    CancelTimer();
    Reveal(true);
}

void UTypewriterTextBlock::SkipToNextText() { Advance(); }

void UTypewriterTextBlock::SkipAllRemaining()
{
    if (bSkipping || Lines.IsEmpty()) return;
    TGuardValue<bool> Skipping(bSkipping, true);
    const uint64 Last = NextId;
    while (!Lines.IsEmpty())
    {
        // Operate on surviving members of the original batch, wherever callbacks inserted new lines.
        // Move only the line being consumed. Insertions retain their relative order.
        const int32 Next = Lines.IndexOfByPredicate([Last](const FLine& Line) { return Line.Id <= Last; });
        if (Next == INDEX_NONE) break;
        if (Next > 0)
        {
            FLine Original = MoveTemp(Lines[Next]);
            Lines.RemoveAt(Next);
            Lines.Insert(MoveTemp(Original), 0);
        }
        const auto Front = Lines[0].Id;
        if (Phase == EPhase::Idle) Start(true);
        if (Lines.IsEmpty() || Lines[0].Id != Front || Phase == EPhase::Idle) return;
        Advance(true);
        if (Phase != EPhase::Idle || (!Lines.IsEmpty() && Lines[0].Id == Front)) return;
    }
    if (!Lines.IsEmpty() && Phase == EPhase::Idle) Start();
}

void UTypewriterTextBlock::ClearTextQueue(bool bImmediate)
{
    if (!bImmediate && !Lines.IsEmpty() && Phase != EPhase::Idle)
    {
        Lines.SetNum(1);
        bDiscardAfterLine = true;
        return;
    }
    Lines.Reset();
    Stop(true);
    if (Lines.IsEmpty() && bImmediate) SetText(FText::GetEmpty());
}

void UTypewriterTextBlock::ReleaseSlateResources(bool bReleaseChildren)
{
    Stop(false);
    Lines.Reset();
    Super::ReleaseSlateResources(bReleaseChildren);
}

bool UTypewriterTextBlock::IsDisplaying() const { return Phase == EPhase::Revealing && !bIsPaused; }
bool UTypewriterTextBlock::IsInDwell() const { return Phase == EPhase::Dwell && !bIsPaused; }
bool UTypewriterTextBlock::IsIdle() const { return Phase == EPhase::Idle; }
float UTypewriterTextBlock::GetCurrentDisplayProgress() const
{
    return Phase != EPhase::Revealing || FullString.IsEmpty() ? 1.f : float(CharacterIndex) / FullString.Len();
}

void UTypewriterTextBlock::InsertTextAt(const FText& InText, int32 Index)
{
    if (InText.IsEmpty()) return;
    const FLine Added{++NextId, InText};
    const int32 LineIndex = FMath::Clamp(Index, IsIdle() ? 0 : 1, Lines.Num());
    EditQueue(LineIndex == 0, [&](TArray<FLine>& Queue)
    {
        Queue.Insert(Added, FMath::Min(LineIndex, Queue.Num()));
    });
}

void UTypewriterTextBlock::EditLine(int32 Index, const FText* Replacement)
{
    // Address an existing line by identity. The proposed queue can have a different prefix.
    const uint64 Original = Lines[Index].Id;
    const uint64 NewId = Replacement ? ++NextId : 0;
    EditQueue(Index == 0, [&](TArray<FLine>& Queue)
    {
        const int32 LineIndex = &Queue == &Lines ? Index : Queue.IndexOfByPredicate(
            [Original](const FLine& Line) { return Line.Id == Original; });
        if (LineIndex == INDEX_NONE) return;
        if (Replacement) Queue[LineIndex] = {NewId, *Replacement};
        else Queue.RemoveAt(LineIndex);
    });
}

void UTypewriterTextBlock::RemoveTextAt(int32 Index)
{
    if (!Lines.IsValidIndex(Index)) return;
    if (!Index) Advance();
    else EditLine(Index, nullptr);
}

void UTypewriterTextBlock::ReplaceTextAt(const FText& InText, int32 Index)
{
    if (Lines.IsValidIndex(Index) && !InText.IsEmpty()) EditLine(Index, &InText);
}

void UTypewriterTextBlock::PauseTypewriter()
{
    if (!Current(Generation) || IsIdle() || bIsPaused) return;
    auto& Timers = GetWorld()->GetTimerManager();
    PausedRemaining = FMath::Max(0.f, Timers.GetTimerRemaining(Timer));
    Timers.ClearTimer(Timer);
    bIsPaused = true;
}

void UTypewriterTextBlock::ResumeTypewriter()
{
    if (!bIsPaused) return;
    bIsPaused = false;
    Schedule(PausedRemaining);
}

void UTypewriterTextBlock::GetQueuedTexts(TArray<FText>& Out) const
{
    Out.Reset(Lines.Num());
    for (const auto& Line : Lines) Out.Add(Line.Text);
}

void UTypewriterTextBlock::SetDisplayDelayMinMax(const FVector2D& Range)
{
    DisplayDelayMinMax = Range;
    if (!IsDisplaying()) return;
    if (FMath::Max(Range.X, Range.Y) <= 0) SkipToEndOfCurrentText();
    else Schedule(FMath::RandRange(FMath::Min(Range.X, Range.Y), FMath::Max(Range.X, Range.Y)));
}

void UTypewriterTextBlock::SetNextTextDelay(float Seconds)
{
    NextTextDelay = FMath::Max(0.f, Seconds);
    if (IsInDwell()) Schedule(NextTextDelay);
}

void UTypewriterTextBlock::SetUseTypewriterEffect(const bool InUseTypewriterEffect)
{
    const bool bWasUsingTypewriter = bUseTypewriterEffect;
    bUseTypewriterEffect = InUseTypewriterEffect;

    // Mid-typewriter ON-to-OFF toggle: skip to end of current string. "Stop being patient about per-char
    // reveal; show everything from here." The OFF-to-ON direction is a no-op — if the OFF-mode short-circuit
    // had already revealed the full string and we're in dwell, there's no typewriter state to "resume." Future
    // queued strings will use typewriter mode naturally.
    if (bWasUsingTypewriter && !InUseTypewriterEffect)
    {
        SkipToEndOfCurrentText();
    }
}

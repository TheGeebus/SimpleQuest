// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Events/QuestDeactivatedEvent.h"
#include "GameplayTagContainer.h"
#include "Quests/Types/QuestDeferredCompletion.h"
#include "Quests/Types/QuestEventPayload.h"
#include "Quests/Types/QuestObjectiveRuntimeContext.h"
#include "Quests/Types/QuestRewardContext.h"
#include "QuestToDo.generated.h"

class UQuestlineGraph;
class UQuestNodeBase;
class UQuestObjective;

/** The kinds of work that go on the quest manager's to-do list. What each one does, stage by stage, is in QuestManagerToDo.cpp. */
UENUM()
enum class EQuestToDoKind : uint8
{
	None,
	FollowWire,            // activate what a wire leads to
	Activate,              // activate one node: refuse it, offer it, or start it
	Offer,                 // offer a quest through its giver
	Start,                 // start a Step or a Quest
	TellEntry,             // publish ENTRY RECORDED for one activation
	StartQuestline,        // start a questline
	LoadQuestline,         // start a questline that is still being loaded
	Complete,              // complete a Step or a Quest
	CompleteQuestline,     // complete a questline
	ReachQuestlineExit,    // complete the questline whose exit was reached
	ReachQuestExit,        // complete the Quest whose exit was reached
	GrantRewards,          // grant a set of rewards, one after the other
	TellGranted,           // publish REWARD GRANTED for what one reward granted
	FollowDeactivation,    // deactivate what a wire leads to
	Deactivate,            // deactivate a Step, a Quest, or a questline
	UtilityWork,           // a utility node's own work, then its Forward output
	Give,                  // start a quest that was given
	CompleteFromOutside,   // Resolve Quest on an active quest
	CompleteNow,           // complete a quest that nothing holds back, and first the questline it places
	EndQuestlineRun,       // End Questline Run
	Block,                 // block or unblock a list of quests
	FinishCount,           // complete a counting objective that has reached its count
	FinishObjective,       // complete a Step whose objective has finished
	TellPrerequisites,     // publish whatever has changed about a quest's prerequisites since subscribers were last told
	Wake,                  // after a load: start a node that was waiting on prerequisites, if they are met now
	UseOutcome,            // after a load: give an active quest the completion it was holding
};

/**
 * One piece of quest work, and how far it has got.
 *
 * Everything the quest manager does that publishes more than one event is on its to-do list as one of these while it is under way. Stage
 * is the next thing to do, and it is moved on before that thing is done. So whatever a subscriber does in the middle, the list says what
 * is still to come. That is what lets a game be saved from inside any event: the save takes the list along, and loading it carries on
 * from there.
 *
 * An item holds everything its later stages need, because the node may have been activated again by then, and after a load the node
 * remembers nothing.
 */
USTRUCT()
struct SIMPLEQUEST_API FQuestToDo
{
	GENERATED_BODY()

	FQuestToDo() = default;
	FQuestToDo(const EQuestToDoKind InKind, const UQuestNodeBase* InNode, const int32 InSince) : Kind(InKind), Since(InSince), Node(InNode) {}

	UPROPERTY(SaveGame)
	EQuestToDoKind Kind = EQuestToDoKind::None;

	/** The next stage to do. */
	UPROPERTY(SaveGame)
	int32 Stage = 0;

	/** UQuestManagerSubsystem::StartsAndEndingsSoFar from when this began. Whatever started or ended after that did so while this was under way. */
	UPROPERTY(SaveGame)
	int32 Since = 0;

	/** The node this is about. A save names it by its QuestContentGuid. Null for a questline that was started on its own. */
	UPROPERTY(Transient)
	TObjectPtr<const UQuestNodeBase> Node;

	UPROPERTY(SaveGame)
	FGuid NodeGuid;

	/** For what a wire or an exit leads to: the node it comes from. */
	UPROPERTY(Transient)
	TObjectPtr<const UQuestNodeBase> From;

	UPROPERTY(SaveGame)
	FGuid FromGuid;

	/** The name a wire gives the node it leads to. It can be any of the node's tags. After a load it is the node's own tag. */
	UPROPERTY(SaveGame)
	FName NodeTagName = NAME_None;

	/** The quest or the questline this is about. */
	UPROPERTY(SaveGame)
	FGameplayTag Tag;

	/** The outcome, and how it came about. */
	UPROPERTY(SaveGame)
	FQuestDeferredCompletion Completion;

	/** What an activation carries. */
	UPROPERTY(SaveGame)
	FQuestObjectiveRuntimeContext Context;

	/** For a start: every activation that led to it. A Quest that was waiting on prerequisites can have several. */
	UPROPERTY(SaveGame)
	TArray<FQuestObjectiveRuntimeContext> Arrivals;

	/** For a completion: the origin chain for what it leads to. */
	UPROPERTY(SaveGame)
	TArray<FGameplayTag> Chain;

	/** For a completion: which one it is, so everything it leads to can tell it from any other. */
	UPROPERTY(SaveGame)
	FOriginatingEventID EventID;

	/** What the events of this piece of work carry. Put together when it began, because the node can have moved on since. */
	UPROPERTY(SaveGame)
	FQuestEventPayload Payload;

	/** What a reward granted, one entry for each REWARD GRANTED. */
	UPROPERTY(SaveGame)
	TArray<FQuestRewardContext> Grants;

	/** What a block, or an unblock, reaches. */
	UPROPERTY(SaveGame)
	TArray<FGameplayTag> Targets;

	/** The graph to start or to end. */
	UPROPERTY(SaveGame)
	TSoftObjectPtr<UQuestlineGraph> Graph;

	/** Who gave the quest that is starting. */
	UPROPERTY(SaveGame)
	TSoftObjectPtr<AActor> Giver;

	/** Payload.CompletionTrigger.TriggeredActor, for a save. That one is a hard reference, which would keep the level it is in loaded. */
	UPROPERTY(SaveGame)
	TSoftObjectPtr<AActor> TriggeredActor;

	/** The quest whose output an activation comes from. Not the same as From, which a hold doesn't match when this is empty. */
	UPROPERTY(SaveGame)
	FName SourceTagName = NAME_None;

	/** Quest time when this began. */
	UPROPERTY(SaveGame)
	double Time = 0.0;

	/** For UtilityWork: how many pieces the node's work comes in. */
	UPROPERTY(SaveGame)
	int32 Count = 0;

	/** TimesInterrupted on the game's record of the Step (FQuestToDoNodeState), from when the Step's start began. */
	UPROPERTY(Transient)
	int32 TimesInterrupted = 0;

	UPROPERTY(SaveGame)
	EDeactivationSource DeactivationSource = EDeactivationSource::Internal;

	/** Context replaces whatever the node was last activated with. */
	UPROPERTY(SaveGame)
	bool bStamps = false;

	UPROPERTY(SaveGame)
	bool bBypassGiverGate = false;

	UPROPERTY(SaveGame)
	bool bBypassPrerequisites = false;

	/** A Quest or a questline that starts what is inside it, and stops when it is called off itself. */
	UPROPERTY(SaveGame)
	bool bIsEntry = false;

	/** A start that announces nothing, because the Quest is already Live. */
	UPROPERTY(SaveGame)
	bool bIsReentry = false;

	/** ACTIVATED already went out, when the quest was offered. */
	UPROPERTY(SaveGame)
	bool bWasOffered = false;

	/** The quest was running or offered when Resolve Quest completed it. */
	UPROPERTY(SaveGame)
	bool bWasActive = false;

	/** Whether the last event that said so told subscribers the prerequisites are met. */
	UPROPERTY(SaveGame)
	bool bToldSatisfied = false;

	/** The Step was ended or resolved while it was starting, so it gets no objective. Only for a save. TimesInterrupted says so otherwise. */
	UPROPERTY(SaveGame)
	bool bWasInterrupted = false;

	/** An outcome that Resolve Quest stored takes the place of starting what is inside. */
	UPROPERTY(SaveGame)
	bool bUsesStoredOutcome = false;

	/** The quest had the Deactivated fact already, so nobody is told again. */
	UPROPERTY(SaveGame)
	bool bSaysNothing = false;

	/** For a Quest or a questline: the deactivation ends everything inside first, and follows no Deactivated output. */
	UPROPERTY(SaveGame)
	bool bEndsInside = false;

	/** For a Quest or a questline: its Deactivated output is followed first, and it is deactivated only if nothing inside is running then. */
	UPROPERTY(SaveGame)
	bool bWiresDecide = false;

	/** For Block: whether it blocks or unblocks, and whether it deactivates the targets as well. */
	UPROPERTY(SaveGame)
	bool bBlocks = false;

	UPROPERTY(SaveGame)
	bool bAlsoDeactivates = false;
};

/**
 * What one game knows about one placement that no fact says.
 *
 * The quest manager keeps one for each placement while the game runs (UQuestManagerSubsystem::NodeRecords), because the node itself is
 * shared with every other game that runs the questline. A save writes them out. Everything from StartedAt to bWasGiverGated is kept
 * current while the game runs. The rest are still worked out as a save is made.
 */
USTRUCT()
struct SIMPLEQUEST_API FQuestToDoNodeState
{
	GENERATED_BODY()

	/**
	 * UQuestManagerSubsystem::StartsAndEndingsSoFar when this placement's latest run started. A quest that completes is ended by nothing
	 * from outside, so this is how something made for its last run is told from the run it is in now. A Quest that is entered again
	 * while it runs has not started again, and this stays as it is.
	 */
	UPROPERTY(SaveGame)
	int32 StartedAt = 0;

	/**
	 * The same counter when something last ended this placement from outside: Deactivate Quest, Resolve Quest, or its run ending.
	 * RunEndedAt counts only the last of those, where everything around the node ended too. A completion goes by that one, because a
	 * Step can complete, loop back, and be deactivated on its own while its first completion still has wires to follow. All three are
	 * on the same count as FQuestToDo::Since.
	 */
	UPROPERTY(SaveGame)
	int32 EndedAt = 0;

	UPROPERTY(SaveGame)
	int32 RunEndedAt = 0;

	/**
	 * The completions this placement has already answered to, so that one which reaches it again by a second route is answered once. A
	 * Quest keeps the ones that completed it lately. A Prerequisite Gate keeps the last one it passed on.
	 */
	UPROPERTY(SaveGame)
	TArray<FOriginatingEventID> HandledEvents;

	/**
	 * For a Quest: every activation that has reached it and not started it yet, in order. There is more than one only while it waits on
	 * its prerequisites. Each starts its own entries when the Quest starts, so several outcomes that lead into one waiting Quest all
	 * count. In a save, a quest that waits for its giver has the one activation it was offered with here instead.
	 */
	UPROPERTY(SaveGame)
	TArray<FQuestObjectiveRuntimeContext> Arrivals;

	/**
	 * While this placement waits on its prerequisites: the tag it was activated by, which it starts under. Not saved: after a load it
	 * waits under its own tag.
	 */
	UPROPERTY()
	FGameplayTag DeferredTag;

	/**
	 * The completion that last activated this placement or woke it from waiting, if one did. A Prerequisite Gate reads it to pass one
	 * completion on once. Not saved: a load takes it from the activation the placement was waiting with.
	 */
	UPROPERTY()
	FOriginatingEventID LastIncomingEventID;

	/**
	 * For a Step: the objective this game is running for it, until the Step lets go of it. One that has completed is kept to the end
	 * of the frame it completed in. The game's quest manager is the objective's outer. Not saved: a load starts a new one.
	 */
	UPROPERTY()
	TObjectPtr<UQuestObjective> Objective;

	/**
	 * For a Step: what it was last started with - the caller's input, with what the manager stamped on it. The Step's events carry
	 * it, and its completion passes the origin chain on. Cleared when the Step is deactivated or its run ends. Not saved: a load
	 * takes it from the Step's latest start in the quest's history.
	 */
	UPROPERTY()
	FQuestObjectiveRuntimeContext Received;

	/**
	 * For a Step: what its objective last completed with, and what that completion passes on to whatever the Step leads to. Kept
	 * until the completion goes through, which unmet prerequisites can put off.
	 */
	UPROPERTY()
	FQuestObjectiveTriggerContext CompletionContext;

	UPROPERTY()
	FQuestObjectiveActivationParams ForwardParams;

	/**
	 * For a Step: how many times UQuestStep::InterruptObjective has been called in this game - something other than the objective
	 * decided how the Step ends. Compared before and after game code runs while the Step starts, and while its objective finishes,
	 * because either can be when that happens. It only goes up.
	 */
	UPROPERTY()
	int32 TimesInterrupted = 0;

	/**
	 * What the node was last activated with: the caller's input, with what the manager stamped on it before the node's Activate ran. A
	 * node that waits keeps it for as long as it waits, whether on its prerequisites or on its giver. A Step takes it as
	 * Received when it starts, and a utility node passes it on with its activation. Not saved as it is: a save writes what a waiting
	 * node has, and a load puts it back here.
	 */
	UPROPERTY()
	FQuestObjectiveRuntimeContext Pending;

	/**
	 * UQuestManagerSubsystem::StartsAndEndingsSoFar from when what the node is doing now began: the completion that activated it, for a
	 * utility node, or its own DEACTIVATED. The node passes it on, so everything one completion leads to goes by the same moment.
	 * INDEX_NONE while the node is doing nothing. The manager sets it for the length of each call into the node.
	 */
	int32 ActingSince = INDEX_NONE;

	/**
	 * The manager offered this placement through a giver. Prerequisites then gate activation as well: the give checks them. Without
	 * it a Step activates at once. Either way, a running Step's prerequisites keep gating it as EPrerequisiteGateMode says - the give
	 * adds an earlier check, it doesn't replace the later ones.
	 */
	UPROPERTY(SaveGame)
	bool bWasGiverGated = false;

	/** The Step is active, but its objective wasn't running: it hadn't started yet, or it had already finished. */
	UPROPERTY(SaveGame)
	bool bNoObjective = false;

	/** The quest, if it was waiting for its giver. */
	UPROPERTY(SaveGame)
	FGameplayTag OfferedTag;

	/** The quest is active, but wasn't reporting on its prerequisites yet. */
	UPROPERTY(SaveGame)
	bool bNotWatched = false;

	/** Subscribers hadn't been told yet where the prerequisites stand. The two flags are what they had been told last. */
	UPROPERTY(SaveGame)
	bool bTellsLater = false;

	UPROPERTY(SaveGame)
	bool bToldSatisfied = false;

	UPROPERTY(SaveGame)
	bool bToldEnabled = false;
};

/** What a save keeps of the quest manager's to-do list. There is only something on it if the game was saved from inside an event. */
USTRUCT()
struct SIMPLEQUEST_API FQuestToDoList
{
	GENERATED_BODY()

	/** The last one is done first. */
	UPROPERTY(SaveGame)
	TArray<FQuestToDo> Items;

	/** The questlines the items are about. After a load, nothing on the list is done until each of these, at least, has been restored. */
	UPROPERTY(SaveGame)
	TArray<FSoftObjectPath> Graphs;

	/** UQuestManagerSubsystem::StartsAndEndingsSoFar, counted from the last load. Every Since, StartedAt, and EndedAt in here is on it. */
	UPROPERTY(SaveGame)
	int32 StartsAndEndingsSoFar = 0;

	/** By QuestContentGuid. Only nodes there is something to say about. */
	UPROPERTY(SaveGame)
	TMap<FGuid, FQuestToDoNodeState> Nodes;

	UPROPERTY(SaveGame)
	TMap<FGameplayTag, int32> QuestlineEndedAt;
};

/**
 * Keeps an item on the to-do list while game code has control, for work that comes right after it. In play the caller does that work
 * itself. The item is only there for a save made in the meantime, and loading one does the work from the item.
 */
struct SIMPLEQUEST_API FScopedQuestToDo
{
	FScopedQuestToDo(class UQuestManagerSubsystem* InManager, const FQuestToDo& Item);
	~FScopedQuestToDo();
	UE_NONCOPYABLE(FScopedQuestToDo);

private:
	class UQuestManagerSubsystem* Manager;
	int32 Index = INDEX_NONE;
};

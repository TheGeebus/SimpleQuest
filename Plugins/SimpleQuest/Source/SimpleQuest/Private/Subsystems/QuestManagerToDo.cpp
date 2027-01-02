// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Subsystems/QuestManagerSubsystem.h"

#include "Events/QuestActivatedEvent.h"
#include "Events/QuestBlockedEvent.h"
#include "Events/QuestDeactivatedEvent.h"
#include "Events/QuestDeactivateRequestEvent.h"
#include "Events/QuestEndedEvent.h"
#include "Events/QuestRewardGrantedEvent.h"
#include "Events/QuestStartedEvent.h"
#include "Events/QuestTriggerDeactivatedEvent.h"
#include "Events/QuestTriggerResponseEvent.h"
#include "Events/QuestUnblockedEvent.h"
#include "GameplayTagsManager.h"
#include "Objectives/CountingQuestObjective.h"
#include "Quests/ActivationGroupSetterNode.h"
#include "Quests/PrereqGateNode.h"
#include "Quests/Quest.h"
#include "Quests/QuestlineGraph.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/QuestRewardNode.h"
#include "Quests/QuestStep.h"
#include "Quests/Types/QuestOutcomeTags.h"
#include "Quests/Types/QuestRewardActivationContext.h"
#include "Quests/Types/QuestToDo.h"
#include "Quests/Types/SimpleQuestSaveSnapshot.h"
#include "Rewards/QuestRewardBase.h"
#include "SimpleQuestLog.h"
#include "UObject/StrongObjectPtr.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Utilities/QuestActivationGuard.h"
#include "Utilities/QuestLifecycleQuery.h"
#include "Utilities/QuestPublish.h"
#include "Utilities/QuestTagComposer.h"

/*
 * The quest manager's to-do list. FQuestToDo says what it is for.
 *
 * How to write a stage:
 *   - It changes state, publishes at most one event or calls one piece of game code, and does nothing after that. Whatever comes next is
 *     the next stage, or an item it adds with DoNext.
 *   - Several facts that change together go in one FScopedFactChanges.
 *   - It returns false only if there was nothing left to do. One that publishes something returns true even if it is the last, and the stage
 *     after it returns false. A save made while it publishes has moved on to that stage already.
 *   - Item is a copy. To keep something for a later stage, write it to ToDo[RunningToDo].
 */

FScopedQuestToDo::FScopedQuestToDo(UQuestManagerSubsystem* InManager, const FQuestToDo& Item) : Manager(InManager)
{
	if (Manager) { Index = Manager->ToDo.Add(Item); }
}

FScopedQuestToDo::~FScopedQuestToDo()
{
	if (Manager) { Manager->ToDo.SetNum(Index); }
}

/**
 * Says on this game's record of a node that the node is acting since a given moment, for as long as this lives, then puts back what the
 * record said before. The record is looked up again at the end, because game code runs in between and can add records.
 */
struct FScopedQuestNodeActing
{
	FScopedQuestNodeActing(UQuestManagerSubsystem& InManager, const UQuestNodeBase& InNode, const int32 Since)
		: Manager(InManager), Node(InNode), Before(InManager.ReadRecord(InNode).ActingSince)
	{
		Manager.RecordOf(Node).ActingSince = Since;
	}
	~FScopedQuestNodeActing() { Manager.RecordOf(Node).ActingSince = Before; }
	UE_NONCOPYABLE(FScopedQuestNodeActing);

private:
	UQuestManagerSubsystem& Manager;
	const UQuestNodeBase& Node;
	const int32 Before;
};

/**
 * Puts what an activation came with on this game's record of the node it reached, which is where the rest of the activation reads it.
 * A Step that is running or offered turns another activation away and keeps what it was started or offered with, so for one of those
 * this puts the Step's own back at the end. What the refused activation came with is there in between: ACTIVATION FAILED is published
 * from it, so the event names who asked, and a hold copies it.
 */
struct FScopedQuestActivationContext
{
	FScopedQuestActivationContext(UQuestManagerSubsystem& InManager, const UQuestNodeBase& InNode, const FQuestObjectiveRuntimeContext& CameWith)
		: Manager(InManager), Node(InNode), Since(InManager.StartsAndEndingsSoFar)
		, bKeepsItsOwn(InNode.IsStepNode() && (FQuestLifecycleQuery::IsLive(InManager.WorldState, InNode.GetContextualTag())
			|| FQuestLifecycleQuery::IsPendingGiver(InManager.WorldState, InNode.GetContextualTag())))
	{
		FQuestObjectiveRuntimeContext& Pending = Manager.RecordOf(Node).Pending;
		if (bKeepsItsOwn) ItsOwn = Pending;
		Pending = CameWith;
	}
	~FScopedQuestActivationContext()
	{
		// A subscriber to ACTIVATION FAILED can end the Step and start or offer it again. What is on the record then came with that.
		if (bKeepsItsOwn && !Manager.EndedSince(Since, &Node, FGameplayTag())) Manager.RecordOf(Node).Pending = ItsOwn;
	}
	UE_NONCOPYABLE(FScopedQuestActivationContext);

private:
	UQuestManagerSubsystem& Manager;
	const UQuestNodeBase& Node;
	const int32 Since;
	const bool bKeepsItsOwn;
	FQuestObjectiveRuntimeContext ItsOwn;
};

void UQuestManagerSubsystem::WorkThrough(const TArray<FQuestToDo>& Items)
{
	const int32 Before = ToDo.Num();
	for (int32 i = Items.Num() - 1; i >= 0; --i) { ToDo.Add(Items[i]); }
	WorkDownTo(Before);
}

void UQuestManagerSubsystem::WorkDownTo(const int32 Remaining)
{
	while (ToDo.Num() > Remaining)
	{
		const int32 Index = ToDo.Num() - 1;
		const FQuestToDo Item = ToDo[Index];

		// Moved on first, so a save made during this stage carries on with the next one.
		++ToDo[Index].Stage;

		// A new game or a load leaves nothing to carry on with.
		const TGuardValue<int32> RunningGuard(RunningToDo, Index);
		if (StateReplacedAt > Item.Since || !DoStage(Item)) { ToDo.SetNum(Index); }
	}
}

void UQuestManagerSubsystem::DoNext(const TArray<FQuestToDo>& Items)
{
	// Each one goes under the ones before it, so they are done in the order they were added.
	for (const FQuestToDo& Item : Items) { ToDo.Insert(Item, RunningToDo + 1); }
}

bool UQuestManagerSubsystem::EndedSince(const int32 Since, const UQuestNodeBase* Node, const FGameplayTag QuestlineTag) const
{
	if (!Node) return QuestlineEndedAt.FindRef(QuestlineTag) > Since;

	// A run that started after Since counts. The one before it is over, even if nothing from outside ended it.
	const FQuestToDoNodeState& Record = ReadRecord(*Node);
	return Record.EndedAt > Since || Record.StartedAt > Since;
}

bool UQuestManagerSubsystem::HasToDo(const UQuestNodeBase* Node, const EQuestToDoKind Kind) const
{
	return ToDo.ContainsByPredicate([this, Node, Kind](const FQuestToDo& Item)
	{
		return Item.Kind == Kind && Item.Node == Node && Item.Since >= StateReplacedAt;
	});
}

bool UQuestManagerSubsystem::DoStage(const FQuestToDo& Item)
{
	switch (Item.Kind)
	{
	case EQuestToDoKind::Activate:            return DoActivate(Item);
	case EQuestToDoKind::Offer:               return DoOffer(Item);
	case EQuestToDoKind::Start:               return DoStart(Item);
	case EQuestToDoKind::StartQuestline:      return DoStartQuestline(Item);
	case EQuestToDoKind::Complete:            return DoComplete(Item);
	case EQuestToDoKind::CompleteQuestline:   return DoCompleteQuestline(Item);
	case EQuestToDoKind::CompleteNow:         return DoCompleteNow(Item);
	case EQuestToDoKind::CompleteFromOutside: return DoCompleteFromOutside(Item);
	case EQuestToDoKind::GrantRewards:        return DoGrantRewards(Item);
	case EQuestToDoKind::TellGranted:         return DoTellGranted(Item);
	case EQuestToDoKind::Deactivate:          return DoDeactivate(Item);
	case EQuestToDoKind::UtilityWork:         return DoUtilityWork(Item);
	case EQuestToDoKind::Give:                return DoGive(Item);
	case EQuestToDoKind::Block:               return Item.bBlocks ? DoBlock(Item) : DoUnblock(Item);
	default: break;
	}

	// The rest are done in one go.
	if (Item.Stage > 0) return false;
	switch (Item.Kind)
	{
	case EQuestToDoKind::FollowWire:         FollowWire(Item); break;
	case EQuestToDoKind::FollowDeactivation: FollowDeactivation(Item); break;
	case EQuestToDoKind::ReachQuestlineExit: ReachQuestlineExit(Item); break;
	case EQuestToDoKind::ReachQuestExit:     ReachQuestExit(Item); break;
	case EQuestToDoKind::TellEntry:          TellEntry(Item); break;
	case EQuestToDoKind::LoadQuestline:      LoadAndStartQuestline(Item); break;
	case EQuestToDoKind::EndQuestlineRun:    EndQuestlineRun(Item.Graph.LoadSynchronous()); break;
	case EQuestToDoKind::FinishCount:
		if (EndedSince(Item.Since, Item.Node, Item.Tag)) break;   // a subscriber to the PROGRESS did, and can have started it again
		if (const UQuestStep* Step = Cast<UQuestStep>(Item.Node))
		{
			if (UCountingQuestObjective* Counter = Cast<UCountingQuestObjective>(ReadRecord(*Step).Objective.Get()))
			{
				Counter->FinishCount(Item.Completion.OutcomeTag, Item.Payload.CompletionTrigger);
			}
		}
		break;
	case EQuestToDoKind::FinishObjective:
		if (const UQuestStep* Step = Cast<UQuestStep>(Item.Node))
		{
			Step->FinishAs(MakeNodeCall(), Item.Context, Item.Payload.CompletionTrigger, Item.Completion.CallerParams, Item.Completion.OutcomeTag, Item.Completion.PathIdentity);
		}
		break;
	case EQuestToDoKind::TellPrerequisites: ReevaluateEnablementWatch(Item.Tag); break;
	case EQuestToDoKind::Wake:              WakeRestored(Item.Node, Item.Since); break;
	case EQuestToDoKind::UseOutcome:        UseRestoredOutcome(Item.Node, Item.Tag); break;
	default: break;
	}
	return false;
}

/*----------------------------------------------------------------------------------------------------------------*
 * What wires and exits lead to
 *----------------------------------------------------------------------------------------------------------------*/

FQuestToDo UQuestManagerSubsystem::MakeFollowWire(const FName DestTagName, const UQuestNodeBase* From, const int32 Since, const EQuestActivationProvenance Provenance) const
{
	FQuestToDo Item(EQuestToDoKind::FollowWire, LoadedNodeInstances.FindRef(DestTagName), Since);
	Item.NodeTagName = DestTagName;
	Item.From = From;
	Item.Context.Provenance = Provenance;
	return Item;
}

void UQuestManagerSubsystem::FollowWire(const FQuestToDo& Item)
{
	const UQuestNodeBase* Dest = Item.Node;
	const FName DestTagName = Item.NodeTagName;
	const FQuestObjectiveRuntimeContext& Context = Item.Context;
	if (!Dest)
	{
		ActivateNodeByTag(DestTagName, Context.Provenance, Context.IncomingOutcomeTag, Item.SourceTagName, Item.bBypassGiverGate, Item.bBypassPrerequisites);   // reports it
		return;
	}

	// Deactivate Quest leaves what runs inside a Quest or a questline to its wiring unless Deactivate Inner Graphs is on, so stopping the
	// rest of its start is up to us. Everything else that ends it ends what is inside it too, and the check below knows what still happens then.
	const bool bRunEnded = RunEndedSince(Item.Since, Dest);
	if (Item.bIsEntry && !bRunEnded && EndedSince(Item.Since, Item.From, Item.Tag)) return;

	// Before the node gets its context, so one that isn't started keeps the context of an activation it may still be waiting on.
	if (bRunEnded && !FinishesAtOnce(*Dest))
	{
		UE_LOG(LogSimpleQuestActivation, Log,
			TEXT("FollowWire: '%s' not started - the run it belongs to ended while what leads to it was still under way"), *DestTagName.ToString());
		return;
	}

	TOptional<FScopedQuestActivationContext> CameWith;
	if (Item.bStamps) CameWith.Emplace(*this, *Dest, Context);
	const FScopedQuestNodeActing Acting(*this, *Dest, Item.Since);
	const TGuardValue<FName> HoldGuard(ForcedThroughHolds, Item.Completion.bForced ? Item.SourceTagName : FName());
	ActivateNodeByTag(DestTagName, Context.Provenance, Context.IncomingOutcomeTag, Item.SourceTagName, Item.bBypassGiverGate, Item.bBypassPrerequisites);
}

void UQuestManagerSubsystem::MakeDeactivations(const TArray<FName>& TagNames, const UQuestNodeBase* From, const FGameplayTag FromTag, const EDeactivationSource Source, const int32 Since, TArray<FQuestToDo>& Out) const
{
	for (const FName& TagName : TagNames)
	{
		// Each name is in the perspective of the graph the wire was compiled in. State facts live at the canonical tag.
		const FGameplayTag Target = ResolveToCanonicalTag(UGameplayTagsManager::Get().RequestGameplayTag(TagName, false));
		if (!Target.IsValid())
		{
			UE_LOG(LogSimpleQuestActivation, Warning, TEXT("MakeDeactivations: '%s' - deactivation target '%s' resolved to no canonical tag; skipped"),
				*FromTag.ToString(), *TagName.ToString());
			continue;
		}

		FQuestToDo& Item = Out.Emplace_GetRef(EQuestToDoKind::FollowDeactivation, LoadedNodeInstances.FindRef(Target.GetTagName()), Since);
		Item.Tag = Target;
		Item.From = From;
		Item.Payload.OriginTag = FromTag;
		Item.DeactivationSource = Source;
	}
}

void UQuestManagerSubsystem::FollowDeactivation(const FQuestToDo& Item)
{
	// Whatever ended the run ended this too. If it is active again, it is in a new run.
	if (RunEndedSince(Item.Since, Item.From, Item.Payload.OriginTag)) return;

	SetQuestDeactivated(Item.Tag, Item.DeactivationSource);
}

void UQuestManagerSubsystem::MakeExits(const UQuestNodeBase* From, const int32 Since, const TArray<FQuestGraphResolution>& Questlines, const TArray<FQuestBoundaryCompletion>& Quests, const FOriginatingEventID& EventID, const FQuestObjectiveActivationParams& Forward, TArray<FQuestToDo>& Out) const
{
	for (const FQuestGraphResolution& Exit : Questlines)
	{
		FQuestToDo& Item = Out.Emplace_GetRef(EQuestToDoKind::ReachQuestlineExit, nullptr, Since);
		Item.From = From;
		Item.Tag = Exit.GraphTag;
		Item.Completion.OutcomeTag = Exit.OutcomeTag;
		Item.Completion.CallerParams = Forward;

		// The Linked Questline that places it, which completes with it.
		for (const FQuestBoundaryCompletion& Quest : Quests)
		{
			const UQuestNodeBase* QuestNode = LoadedNodeInstances.FindRef(Quest.WrapperTagName);
			if (QuestNode && QuestNode->GetLinkedInnerIdentityTag() == Exit.GraphTag) Item.Node = QuestNode;
		}
	}
	for (const FQuestBoundaryCompletion& Exit : Quests)
	{
		FQuestToDo& Item = Out.Emplace_GetRef(EQuestToDoKind::ReachQuestExit, LoadedNodeInstances.FindRef(Exit.WrapperTagName), Since);
		Item.From = From;
		Item.Tag = UGameplayTagsManager::Get().RequestGameplayTag(Exit.WrapperTagName, false);
		Item.Completion.OutcomeTag = Exit.OutcomeTag;
		Item.Completion.CallerParams = Forward;
		Item.EventID = EventID;
	}
}

void UQuestManagerSubsystem::ReachQuestlineExit(const FQuestToDo& Item)
{
	if (RunEndedSince(Item.Since, Item.From)) return;

	// A linked questline completes together with the node that places it, so if that node is Blocked, they wait together, and reaching that
	// node's exit holds both. One that was started on its own has only its own tag to be Blocked.
	const bool bWaits = Item.Node
		? FQuestLifecycleQuery::IsBlocked(WorldState, Item.Node->GetContextualTag())
		: HoldExitWhileBlocked(Item.Tag, Item.Completion.OutcomeTag, Item.Completion.CallerParams);
	if (!bWaits) CompleteQuestline(Item.Tag, Item.Completion.OutcomeTag, EQuestResolutionSource::Graph, Item.Completion.CallerParams);
}

void UQuestManagerSubsystem::ReachQuestExit(const FQuestToDo& Item)
{
	if (RunEndedSince(Item.Since, Item.From) || !Item.Tag.IsValid()) return;
	FireWrapperBoundaryCompletion(Item.Node, Item.Tag, Item.Completion.OutcomeTag, Item.EventID, Item.Completion.CallerParams);
}

/*----------------------------------------------------------------------------------------------------------------*
 * Completions
 *----------------------------------------------------------------------------------------------------------------*/

bool UQuestManagerSubsystem::DoComplete(const FQuestToDo& Item)
{
	const UQuestNodeBase* Node = Item.Node;   // null when nothing with this tag is loaded
	const FQuestDeferredCompletion& Completion = Item.Completion;
	const FQuestObjectiveTriggerContext& Trigger = Item.Payload.CompletionTrigger;
	if (!Node && Item.Stage > 2) return false;   // the rest is about the node

	switch (Item.Stage)
	{
	case 0:
		if (Item.Tag.IsValid()) WriteCompleted(Item.Tag, Node, Completion.PathIdentity, Item.EventID);
		return true;

	case 1:
		// Append-only history: every completion is recorded, so a quest that completes more than once has each of them.
		if (Item.Tag.IsValid() && QuestStateSubsystem)
		{
			UE_LOG(LogSimpleQuestActivation, Log, TEXT("DoComplete: '%s' outcome='%s' source=%s"),
				*Item.Tag.ToString(),
				*Completion.OutcomeTag.ToString(),
				Completion.Source == EQuestResolutionSource::External ? TEXT("External") : TEXT("Graph"));
			QuestStateSubsystem->RecordResolution(Item.Tag, Completion.OutcomeTag, Completion.PathIdentity, QuestNow(), Completion.Source, Item.EventID);
		}
		return true;

	case 2:
		if (!Item.Tag.IsValid()) return true;
		UnwireStepTriggerSubscriptions(Item.Tag);
		ClearEnablementWatch(Item.Tag);   // it ended, so there is nothing left to report about its prerequisites
		if (QuestSignalSubsystem && !Item.bSaysNothing)
		{
			const FQuestEndedEvent Event(Item.Tag, Completion.OutcomeTag, Completion.Source, Item.Payload);
			if (Node) FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, Event);
			else      QuestSignalSubsystem->PublishMessage(Item.Tag, Event);
		}
		return true;

	// Trigger-side completion, for Steps only, as nothing else has Trigger components. Trigger names the actor whose fire completed the
	// Step, which is how that actor's component knows this is about its own fire.
	case 3:
		if (QuestSignalSubsystem && Node->IsStepNode() && Item.Tag.IsValid())
		{
			FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node,
				FQuestTriggerResponseEvent(Item.Tag, EQuestTriggerResolution::Completed, Completion.OutcomeTag, FGameplayTag(), Trigger));
		}
		return true;

	case 4:
		if (QuestSignalSubsystem && Node->IsStepNode() && Item.Tag.IsValid())
		{
			FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node,
				FQuestTriggerDeactivatedEvent(Item.Tag, EQuestTriggerEndReason::Completed, Completion.OutcomeTag, Trigger));
		}
		return true;

	case 5:
		DoNext(MakeCompletionFollowers(Item));
		return true;

	default:
		return false;
	}
}

TArray<FQuestToDo> UQuestManagerSubsystem::MakeCompletionFollowers(const FQuestToDo& Item) const
{
	const UQuestNodeBase* Node = Item.Node;
	const FQuestObjectiveActivationParams& Forward = Item.Completion.CallerParams;
	TArray<FQuestToDo> Followers;

	// *** ONE ACTIVATION PER DESTINATION PER COMPLETION. *** A destination wired to both the named outcome and Any Outcome is in both lists
	// below. Wiring two routes into one node asks for one arrival, not two: a Grant Rewards node would pay twice. This is about one
	// completion, so a later one activates the same destination again as normal.
	TSet<FName> Destinations;
	const auto ActivateEach = [&](const TArray<FName>& TagNames)
	{
		for (const FName& DestTagName : TagNames)
		{
			bool bAlreadyActivated = false;
			Destinations.Add(DestTagName, &bAlreadyActivated);
			if (bAlreadyActivated)
			{
				UE_LOG(LogSimpleQuestActivation, Verbose,
					TEXT("MakeCompletionFollowers: '%s' is reachable from both the resolved path and Any-Outcome - activating once."), *DestTagName.ToString());
				continue;
			}

			FQuestToDo& Next = Followers.Add_GetRef(MakeFollowWire(DestTagName, Node, Item.Since, EQuestActivationProvenance::ChainCascade));
			Next.bStamps = true;
			Next.Context.IncomingParams = Forward;
			Next.Context.IncomingParams.OriginTag = Item.Tag;
			Next.Context.IncomingParams.OriginChain = Item.Chain;
			Next.Context.IncomingParams.OriginatingEventID = Item.EventID;
			Next.Context.IncomingOutcomeTag = Item.Completion.OutcomeTag;
			Next.SourceTagName = Item.Tag.GetTagName();   // a Quest that this leads to filters its entries by it
			Next.Completion.bForced = Item.Completion.bForced;
		}
	};

	// *** DEACTIVATIONS RUN BEFORE ACTIVATIONS. *** An outcome wired to a Deactivate input means "when this resolves, stop that node." Ahead
	// of what follows, so a completion that closes one branch and opens another leaves the board clear before the new content arrives.
	if (const FQuestNodeTagList* PathDeactivations = Node->GetNextNodesToDeactivateByPath().Find(Item.Completion.PathIdentity))
	{
		MakeDeactivations(PathDeactivations->NodeTags, Node, Item.Tag, EDeactivationSource::Internal, Item.Since, Followers);
	}
	MakeDeactivations(Node->GetNextNodesToDeactivateOnAnyOutcome().Array(), Node, Item.Tag, EDeactivationSource::Internal, Item.Since, Followers);

	// The named outcome's path first, then Any Outcome. In each, the exits come before the nodes, so a Quest that completes here has its
	// facts written before the prerequisites of whatever starts next are checked. An exit completes only what it belongs to: a Step's
	// reaches the questline it was compiled in, and a Linked Questline's reaches the one around that.
	if (const FQuestPathNodeList* PathList = Node->GetNextNodesByPath().Find(Item.Completion.PathIdentity))
	{
		MakeExits(Node, Item.Since, PathList->ResolvedGraphs, PathList->BoundaryCompletions, Item.EventID, Forward, Followers);
		ActivateEach(PathList->NodeTags);
	}
	MakeExits(Node, Item.Since, Node->GetResolvedGraphsOnAnyOutcome(), Node->GetBoundaryCompletionsOnAnyOutcome(), Item.EventID, Forward, Followers);
	ActivateEach(Node->GetNextNodesOnAnyOutcome());
	return Followers;
}

void UQuestManagerSubsystem::CompleteQuestline(const FGameplayTag QuestlineTag, const FGameplayTag OutcomeTag, const EQuestResolutionSource Source, const FQuestObjectiveActivationParams& CompleterContext)
{
	// An Exit always has an outcome. Resolve Quest can be called without one, and then only the Any Outcome rewards are granted.
	if (!QuestlineTag.IsValid() || (!OutcomeTag.IsValid() && Source == EQuestResolutionSource::Graph)) return;

	// An objective's cleanup can reach an Exit while its questline is being ended. Whatever is ending it decides how it ends.
	if (EndingQuestlines.Contains(QuestlineTag))
	{
		UE_LOG(LogSimpleQuestActivation, Log,
			TEXT("CompleteQuestline: '%s' outcome='%s' ignored - the questline is being ended, and whatever is ending it decides how."),
			*QuestlineTag.ToString(), *OutcomeTag.ToString());
		return;
	}

	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("CompleteQuestline: '%s' outcome='%s'"), *QuestlineTag.ToString(), *OutcomeTag.ToString());

	FQuestToDo Item(EQuestToDoKind::CompleteQuestline, nullptr, StartsAndEndingsSoFar);
	Item.Tag = QuestlineTag;
	Item.Time = QuestNow();
	Item.Completion.OutcomeTag = OutcomeTag;
	Item.Completion.PathIdentity = OutcomeTag.GetTagName();   // as for a node, so HasResolvedAtPath can answer for a questline too
	Item.Completion.Source = Source;
	Item.Completion.CallerParams = CompleterContext;
	WorkThrough({ Item });
}

bool UQuestManagerSubsystem::DoCompleteQuestline(const FQuestToDo& Item)
{
	const FQuestDeferredCompletion& Completion = Item.Completion;

	switch (Item.Stage)
	{
	case 0:
		if (QuestStateSubsystem)
		{
			QuestStateSubsystem->RecordResolution(Item.Tag, Completion.OutcomeTag, Completion.PathIdentity, Item.Time, Completion.Source);
		}
		return true;

	case 1:
	{
		const FScopedFactChanges Together(WorldState);
		AddStateFactAcrossPerspectives(Item.Tag, EQuestStateLeaf::Completed);
		UnfinishedRuns.Remove(Item.Tag);

		// The per-run path fact, as WriteCompleted writes for a node. The setting comes from the questline's own graph, because a utility
		// node can be what reaches the Exit, and a utility node never has it.
		const UQuestlineGraph* Graph = LiveGraphsByIdentity.FindRef(Item.Tag).Get();
		if (Graph && Graph->IsCompiledResettableReplay() && !Completion.PathIdentity.IsNone())
		{
			AddPathFactAcrossPerspectives(Item.Tag, Completion.PathIdentity, Completion.CallerParams.OriginatingEventID);
		}
		else if (!Graph)
		{
			UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("DoCompleteQuestline: '%s' not in LiveGraphsByIdentity - path mirror skipped."), *Item.Tag.ToString());
		}
		return true;
	}

	case 2:
		// *** ONLY FOR A QUESTLINE NOBODY ELSE ANNOUNCES. *** One that is placed as a Linked Questline is announced by that node, whose COMPLETED
		// goes out on the questline's tag as well (FQuestPublish::OnAllNodeTags). LiveGraphsByIdentity has exactly the questlines that were
		// started on their own. A questline has no completing node to speak of, so the payload is little more than its tag.
		if (QuestSignalSubsystem && LiveGraphsByIdentity.Contains(Item.Tag))
		{
			FQuestEventPayload Payload;
			// Resolve Quest's caller may have passed details of its own. An Exit has none to add.
			if (Completion.Source == EQuestResolutionSource::External) static_cast<FQuestContextBase&>(Payload) = Completion.CallerParams;
			Payload.NodeInfo.QuestTag = Item.Tag;
			QuestSignalSubsystem->PublishMessage(Item.Tag, FQuestEndedEvent(Item.Tag, Completion.OutcomeTag, Completion.Source, Payload));
		}
		return true;

	case 3:
	{
		// What the questline pays for this outcome, then what it pays for any. The completion never carries the Any Outcome tag itself, so
		// that set has to be asked for.
		TArray<FQuestToDo> Grants;
		for (const FGameplayTag& PaysFor : { Completion.OutcomeTag, TAG_Outcome_AnyOutcome.GetTag() })
		{
			FQuestToDo& Grant = Grants.Emplace_GetRef(EQuestToDoKind::GrantRewards, nullptr, Item.Since);
			Grant.Tag = Item.Tag;
			Grant.Completion.OutcomeTag = PaysFor;
			Grant.Context.IncomingParams = Completion.CallerParams;
			Grant.Context.IncomingOutcomeTag = Completion.OutcomeTag;
		}
		DoNext(Grants);
		return true;
	}

	default:
		return false;
	}
}

bool UQuestManagerSubsystem::DoCompleteNow(const FQuestToDo& Item)
{
	const UQuestNodeBase* Node = Item.Node;
	const FQuestDeferredCompletion& Completion = Item.Completion;

	switch (Item.Stage)
	{
	case 0:
		// The questline that a Linked Questline places completes with it, and first, as it does when one of that questline's own exits is
		// reached. A questline that was started on its own has no node, so this is all of its completion.
		CompleteQuestline(Node ? Node->GetLinkedInnerIdentityTag() : Item.Tag, Completion.OutcomeTag, Completion.Source, Completion.CallerParams);
		return true;

	case 1:
		if (!Node) return false;
		if (!RunEndedSince(Item.Since, Node))
		{
			const TGuardValue<FName> HoldGuard(ForcedThroughHolds, Completion.bForced ? Node->GetContextualTag().GetTagName() : FName());
			ChainToNextNodes(Node, Completion.OutcomeTag, Completion.PathIdentity, MintCascadeEventID(Node), Completion.CallerParams, Completion.Source);
		}
		return true;

	default:
		return false;
	}
}

bool UQuestManagerSubsystem::DoCompleteFromOutside(const FQuestToDo& Item)
{
	const UQuestNodeBase* Node = Item.Node;
	const UQuestStep* Step = Cast<UQuestStep>(Node);

	switch (Item.Stage)
	{
	case 0:
		// A quest that is forced to complete can still say Deactivated from an earlier run. That is over now. For a Quest, finding it again
		// below can then only mean something inside deactivated the Quest just now.
		if (FQuestLifecycleQuery::IsDeactivated(WorldState, Item.Tag)) RemoveStateFactAcrossPerspectives(Item.Tag, EQuestStateLeaf::Deactivated);
		return true;

	case 1:
		if (!Item.Arrivals.IsEmpty() && QuestStateSubsystem)
		{
			const FQuestObjectiveRuntimeContext& Arrival = Item.Arrivals[0];
			QuestStateSubsystem->PublishEntryRecorded(Item.Tag, Arrival.IncomingParams.OriginTag, Arrival.IncomingOutcomeTag, Item.Time,
				Arrival.IncomingParams.OriginatingEventID);
		}
		return true;

	case 2:
		if (Step)
		{
			Step->InterruptObjective(MakeNodeCall());
			return true;
		}
		// A save made during this ends whatever is still running when it is loaded, so until this is done, it is what comes next.
		ToDo[RunningToDo].Stage = 2;
		EndEverythingInside(Item.Tag);
		ToDo[RunningToDo].Stage = 3;
		return true;

	case 3:
		// A finished Step that is forced to complete again wasn't active. Any other has to be still, after its objective's own cleanup.
		if (Step && Item.bWasActive && !FQuestLifecycleQuery::HasActiveLifecycle(WorldState, Item.Tag)) return false;
		if (!Step && FQuestLifecycleQuery::IsDeactivated(WorldState, Item.Tag))
		{
			UE_LOG(LogSimpleQuestActivation, Log,
				TEXT("DoCompleteFromOutside: '%s' was deactivated by something inside it while that was being ended, so it doesn't complete."),
				*Item.Tag.ToString());
			return false;
		}

		// The same cleanup can end the run this quest is in. There is nothing left to complete then.
		if (RunEndedSince(Item.Since, Node, Item.Tag)) return false;

		if (Step) RecordOf(*Step).Received = Item.Context;   // a loaded Step has none, and the completion passes its origin chain on

		// Gone before the quest ends, or a completion it was holding would complete it a second time once its prerequisites are met.
		DropDeferredCompletion(Item.Tag);
		CompleteNow(Item.Tag, Item.Completion, Item.Since);
		return true;

	default:
		return false;
	}
}

/*----------------------------------------------------------------------------------------------------------------*
 * Rewards
 *----------------------------------------------------------------------------------------------------------------*/

bool UQuestManagerSubsystem::DoGrantRewards(const FQuestToDo& Item)
{
	const FQuestCompiledQuestlineRewards* Compiled = LiveQuestlineRewardsByIdentity.Find(Item.Tag.GetTagName());
	const FQuestRewardSet* Set = Compiled ? Compiled->RewardsByOutcome.Find(Item.Completion.OutcomeTag) : nullptr;
	if (!Set || !Set->Rewards.IsValidIndex(Item.Stage)) return false;

	FQuestRewardActivationContext Incoming;
	static_cast<FQuestContextBase&>(Incoming) = Item.Context.IncomingParams;
	Incoming.IncomingOutcomeTag = Item.Context.IncomingOutcomeTag;
	// The questline's own tag, not the completing Step's: a questline with two Exits can complete a second time through a Step that has
	// completed only once.
	Incoming.ResolvingQuestTag = Item.Tag;
	GrantReward(Set->Rewards[Item.Stage], Incoming, Item.Since);
	return true;
}

void UQuestManagerSubsystem::GrantReward(UQuestRewardBase* Reward, const FQuestRewardActivationContext& Incoming, const int32 Since)
{
	// *** EVERY GRANT RUNS ON A COPY THIS GAME OWNS. *** The reward on the questline belongs to the asset and is shared by every game that
	// loads it, so it has no world, and whatever a grant wrote on it would still be there for the next grant and the next game. The copy
	// starts from the authored values and brings its modifiers with it. It is let go once its grants are taken, and held until then,
	// because the grant is game code.
	const TStrongObjectPtr<UQuestRewardBase> Granting(IsValid(Reward) ? DuplicateObject<UQuestRewardBase>(Reward, this) : nullptr);
	if (Granting.IsValid())
	{
		Granting->ClearFlags(RF_Public | RF_Standalone | RF_Transactional | RF_ArchetypeObject);
		Granting->SetFlags(RF_Transient);
	}

	FQuestToDo Item(EQuestToDoKind::TellGranted, nullptr, Since);
	Item.Grants = UQuestRewardNode::TakeGrants(Granting.Get(), Incoming);
	if (!Item.Grants.IsEmpty()) WorkThrough({ Item });
}

bool UQuestManagerSubsystem::DoTellGranted(const FQuestToDo& Item)
{
	if (!Item.Grants.IsValidIndex(Item.Stage) || !QuestSignalSubsystem) return false;

	const FQuestRewardContext& Grant = Item.Grants[Item.Stage];
	UE_LOG(LogSimpleQuestActivation, Log, TEXT("DoTellGranted: granting '%s' (recipient: %s)"),
		*Grant.RewardType.ToString(), Grant.Recipient.IsValid() ? TEXT("targeted") : TEXT("broadcast / instigator"));
	QuestSignalSubsystem->PublishMessage(Grant.RewardType, FQuestRewardGrantedEvent(Grant));
	return true;
}

/*----------------------------------------------------------------------------------------------------------------*
 * Utility nodes
 *----------------------------------------------------------------------------------------------------------------*/

bool UQuestManagerSubsystem::DoUtilityWork(const FQuestToDo& Item)
{
	const UQuestNodeBase* Node = Item.Node;
	if (!Node || Item.Stage > Item.Count) return false;

	// Something a piece of its work leads to can activate the node again, so each piece gets what this activation came with.
	RecordOf(*Node).Pending = Item.Context;
	const FScopedQuestNodeActing Acting(*this, *Node, Item.Since);
	if (Item.Stage < Item.Count) Node->DoWork(MakeNodeCall(), Item.Stage);
	else                         Node->ForwardActivation(MakeNodeCall());
	return true;
}

/*----------------------------------------------------------------------------------------------------------------*
 * Activations and offers
 *----------------------------------------------------------------------------------------------------------------*/

bool UQuestManagerSubsystem::DoActivate(const FQuestToDo& Item)
{
	const UQuestNodeBase* Node = Item.Node;
	const FScopedQuestNodeActing Acting(*this, *Node, Item.Since);

	switch (Item.Stage)
	{
	case 0:
		// Any activation that isn't turned away for being active already clears Deactivated, even one that a block goes on to refuse: a
		// deactivated quest is allowed to start again. One that replays a quest clears what its last run left as well.
		if (Item.Tag.IsValid())
		{
			const bool bRefused = DecideActivation(*Node, Item.Tag, Item.Completion.OutcomeTag, Item.bBypassGiverGate) == EQuestActivationGuardDecision::RefuseBlocked;
			const FScopedFactChanges Together(WorldState);
			if (!bRefused) ResetForReplay(*Node, Item.Tag, Item.bBypassPrerequisites);   // first, because it asks whether the quest was deactivated
			if (FQuestLifecycleQuery::IsDeactivated(WorldState, Item.Tag)) RemoveStateFactAcrossPerspectives(Item.Tag, EQuestStateLeaf::Deactivated);
		}
		return true;

	case 1:
	{
		// Asked again, because a subscriber to one of those facts can have started the node, had it offered, or blocked it.
		const FScopedQuestActivationContext CameWith(*this, *Node, Item.Context);
		ActOnActivation(Item);
		return true;
	}

	default:
		return false;
	}
}

bool UQuestManagerSubsystem::DoOffer(const FQuestToDo& Item)
{
	const UQuestNodeBase* Node = Item.Node;

	switch (Item.Stage)
	{
	case 0:
		RecordOf(*Node).Pending = Item.Context;
		RecordOf(*Node).bWasGiverGated = true;
		SetQuestPendingGiver(Item.Tag);
		return true;

	case 1:
	{
		const FQuestPrereqStatus PrereqStatus = Node->PrerequisiteExpression.EvaluateWithLeafStatus(WorldState, QuestStateSubsystem);
		ToDo[RunningToDo].bToldSatisfied = PrereqStatus.bSatisfied;

		// Cached before anything is published. QueryQuestActivationBlockers reads it, for a designer's query and for the give alike.
		if (QuestStateSubsystem) QuestStateSubsystem->UpdateQuestPrereqStatus(Item.Tag, PrereqStatus);

		UE_LOG(LogSimpleQuestActivation, Log, TEXT("DoOffer: '%s' gated by giver - publishing Activated, prereqs %s"),
			*Item.Tag.ToString(), PrereqStatus.bSatisfied ? TEXT("satisfied") : TEXT("unmet"));
		if (QuestSignalSubsystem) FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, FQuestActivatedEvent(Item.Tag, Item.Payload, PrereqStatus));
		return true;
	}

	case 2:
		// A subscriber may have answered ACTIVATED on the spot, by giving the quest or blocking it. A quest that was given needs no watch. One
		// still waiting is watched from what ACTIVATED told everyone, and starts out not Enabled. ReevaluateEnablementWatch reports what
		// changed since, then publishes ENABLED: now, or once nothing stands in the way.
		if (FQuestLifecycleQuery::IsPendingGiver(WorldState, Item.Tag))
		{
			RegisterEnablementWatch(Item.Tag, Item.Tag.GetTagName(), Node->PrerequisiteExpression, Item.bToldSatisfied, false);
			ReevaluateEnablementWatch(Item.Tag);
		}
		return true;

	case 3:
		// An outcome that Resolve Quest stored, which couldn't take the place of the offer because it has to wait.
		if (FQuestLifecycleQuery::IsPendingGiver(WorldState, Item.Tag)) UseStoredOutcome(Node);
		return true;

	default:
		return false;
	}
}

bool UQuestManagerSubsystem::DoGive(const FQuestToDo& Item)
{
	switch (Item.Stage)
	{
	case 0:
		ClearEnablementWatch(Item.Tag);
		ClearQuestPendingGiver(Item.Tag);
		return true;

	case 1:
		RecordOf(*Item.Node).Pending = Item.Context;
		if (AActor* Giver = Item.Giver.Get()) RecentGiverActors.Add(Item.Node->GetContextualTag(), Giver);

		// The give starts the node by the outcome that reached it when it was offered. A Quest starts the entry wired to that outcome,
		// and the node's history says which outcome it started by, as they would with no giver.
		ActivateNodeByTag(Item.Tag.GetTagName(), EQuestActivationProvenance::GiverGate, Item.Context.IncomingOutcomeTag, NAME_None, true);
		return true;

	default:
		return false;
	}
}

/*----------------------------------------------------------------------------------------------------------------*
 * Starts
 *----------------------------------------------------------------------------------------------------------------*/

bool UQuestManagerSubsystem::CompletesAtOnce(const FGameplayTag QuestTag) const
{
	const FQuestDeferredCompletion* Stored = StoredOutcomes.Find(QuestTag);
	return Stored && (Stored->bForced || !GetCompletionHoldReason(QuestTag));
}

bool UQuestManagerSubsystem::DoStart(const FQuestToDo& Item)
{
	const UQuestNodeBase* Node = Item.Node;
	const UQuestStep* Step = Cast<UQuestStep>(Node);

	// *** A START CAN BE CALLED OFF. *** Each event below runs its subscribers on the spot, and one of them can end this node, or end it and
	// start it again. This start goes no further then: STARTED doesn't go out, and a Step gets no objective. It is in the quest's history
	// all the same.
	const bool bCalledOff = EndedSince(Item.Since, Node, Item.Tag);

	// A Step's prerequisites go on mattering while it runs, so a Step that has any keeps its status current and reports every flip. A
	// Quest's only decide whether it starts.
	const bool bReportsFlips = Step && !Node->PrerequisiteExpression.IsAlways();

	switch (Item.Stage)
	{
	case 0:
		// Only a Step owns a Live fact. A Quest's follows from what runs inside it (DeriveContainerLive), so it comes later.
		if (Step) SetQuestLive(Item.Tag);
		return true;

	case 1:
		if (!Item.bIsReentry)
		{
			// Where the prerequisites stand as the quest starts. Evaluated rather than assumed met: a Step with no giver starts whatever they
			// say and lets them gate its progress or completion instead, and an activation can bypass them. Cached before anything is
			// published, so a subscriber that asks for the status from inside ACTIVATED gets the one the event carries.
			const FQuestPrereqStatus PrereqStatus = Node->PrerequisiteExpression.EvaluateWithLeafStatus(WorldState, QuestStateSubsystem);
			if (bReportsFlips && QuestStateSubsystem) QuestStateSubsystem->UpdateQuestPrereqStatus(Item.Tag, PrereqStatus);

			// What subscribers were last told: this status or, for a given Step, that its prerequisites were met, since a give is refused
			// otherwise.
			ToDo[RunningToDo].bToldSatisfied = Item.bWasOffered || PrereqStatus.bSatisfied;

			// "This quest is now in scope." A quest with a giver published it when it was offered, so it isn't published twice.
			if (!Item.bWasOffered && QuestSignalSubsystem)
			{
				FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, FQuestActivatedEvent(Item.Tag, Item.Payload, PrereqStatus));
			}
		}
		return true;

	case 2:
		// Catch-up replays ACTIVATED and STARTED from this, so a Quest that was entered but never had anything running inside it can be
		// reconstructed. Written before STARTED goes out, so a component that registers from inside that event catches up on it, and written
		// even if a subscriber to ACTIVATED ended the quest, because it did start. For a Step, SetQuestLive already wrote it.
		if (!Item.bIsReentry) MarkQuestStarted(Item.Tag);
		return true;

	case 3:
		// Reports what changed since subscribers were last told, even from inside ACTIVATED.
		if (!Item.bIsReentry && bReportsFlips && !bCalledOff)
		{
			RegisterEnablementWatch(Item.Tag, Item.Tag.GetTagName(), Node->PrerequisiteExpression, Item.bToldSatisfied, false);
			ReevaluateEnablementWatch(Item.Tag);
		}
		return true;

	case 4:
		if (bCalledOff)
		{
			UE_LOG(LogSimpleQuestActivation, Log, TEXT("DoStart: '%s' was ended while it was starting, so that start goes no further."), *Item.Tag.ToString());
		}
		// If Resolve Quest was called before the quest was active, and nothing holds that outcome back now, the quest goes from ACTIVATED
		// straight to COMPLETED and never starts. If a Step's prerequisites are unmet, it starts as usual and the outcome waits for them.
		else if (!Item.bIsReentry && !CompletesAtOnce(Item.Tag) && QuestSignalSubsystem)
		{
			FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, FQuestStartedEvent(Item.Tag, Item.Payload, Item.Giver.Get()));
		}
		return true;

	case 5:
		if (Step)
		{
			if (!bCalledOff) WireStepTriggerSubscriptions(Step);
			AnnounceArrival(Item.Tag, Item.Arrivals[0], Item.Time);
			return true;
		}
		// A Quest completes in place of starting what is inside it.
		ToDo[RunningToDo].bUsesStoredOutcome = StoredOutcomes.Contains(Item.Tag);
		DoNext(MakeEntries(Item, ToDo[RunningToDo].bUsesStoredOutcome));
		return true;

	case 6:
		if (Step || Item.bUsesStoredOutcome) UseStoredOutcome(Node);
		return true;

	case 7:
		if (!Step) return false;

		// A subscriber to one of those events can end the Step, or call Resolve Quest on it and leave the completion waiting on prerequisites.
		// The Step gets no objective then. It would have nothing left to do, and finishing would complete the Step a second time.
		if (Item.bWasInterrupted || ReadRecord(*Step).TimesInterrupted != Item.TimesInterrupted)
		{
			UE_LOG(LogSimpleQuestActivation, Log,
				TEXT("DoStart: '%s' was ended or resolved while it was starting, so that start gets no objective."), *Item.Tag.ToString());
			return false;
		}
		Step->StartObjective(MakeNodeCall(), Item.Arrivals[0], Item.Tag);
		return true;

	default:
		return false;
	}
}

void UQuestManagerSubsystem::AnnounceArrival(const FGameplayTag QuestTag, const FQuestObjectiveRuntimeContext& Arrival, const double EntryTime) const
{
	if (!QuestStateSubsystem) return;
	QuestStateSubsystem->PublishEntryRecorded(QuestTag, Arrival.IncomingParams.OriginTag, Arrival.IncomingOutcomeTag, EntryTime,
		Arrival.IncomingParams.OriginatingEventID);
}

void UQuestManagerSubsystem::TellEntry(const FQuestToDo& Item)
{
	AnnounceArrival(Item.Tag, Item.Context, Item.Time);
}

TArray<FQuestToDo> UQuestManagerSubsystem::MakeEntries(const FQuestToDo& Item, const bool bAnnounceOnly) const
{
	const UQuest* Quest = CastChecked<UQuest>(Item.Node.Get());
	TArray<FQuestToDo> Entries;

	const auto Announce = [&](const FQuestObjectiveRuntimeContext& Arrival)
	{
		FQuestToDo& Next = Entries.Emplace_GetRef(EQuestToDoKind::TellEntry, Item.Node, Item.Since);
		Next.Tag = Item.Tag;
		Next.Context = Arrival;
		Next.Time = Item.Time;
	};
	const auto StartEntry = [&](const FName DestTagName, const FQuestObjectiveRuntimeContext& Arrival)
	{
		FQuestToDo& Next = Entries.Add_GetRef(MakeFollowWire(DestTagName, Item.Node, Item.Since, EQuestActivationProvenance::ChainCascade));
		Next.Tag = Item.Tag;
		Next.bIsEntry = true;
		Next.bStamps = true;
		Next.Context.IncomingParams = Arrival.IncomingParams;
		Next.Context.IncomingParams.OriginTag = Item.Tag;
		Next.Context.IncomingParams.OriginChain.Add(Item.Tag);
	};

	if (bAnnounceOnly)
	{
		for (const FQuestObjectiveRuntimeContext& Arrival : Item.Arrivals) Announce(Arrival);
		return Entries;
	}

	// What starts whichever outcome led here. Once for the Quest, however many arrivals it has, with the first one's context.
	for (const FName& DestTagName : Quest->GetEntryStepTags()) StartEntry(DestTagName, Item.Arrivals[0]);

	// Then each arrival's own routes. Two quests that lead here with different outcomes each start what theirs is wired to.
	for (const FQuestObjectiveRuntimeContext& Arrival : Item.Arrivals)
	{
		// Prerequisites inside the Quest can wait on this.
		Announce(Arrival);

		const FGameplayTag SourceTag = Arrival.IncomingParams.OriginTag;
		const FName SourceTagName = SourceTag.IsValid() ? SourceTag.GetTagName() : NAME_None;
		const auto StartMatching = [&](const FName Path)
		{
			const FQuestEntryRouteList* Routes = Quest->GetEntryStepTagsByPath().Find(Path);
			if (!Routes) return;
			for (const FQuestEntryDestination& Entry : Routes->Destinations)
			{
				if (Entry.SourceFilter == SourceTagName) StartEntry(Entry.DestTag, Arrival);
			}
		};
		if (Arrival.IncomingOutcomeTag.IsValid()) StartMatching(Arrival.IncomingOutcomeTag.GetTagName());
		if (SourceTagName != NAME_None) StartMatching(NAME_None);   // any outcome of that one quest
	}
	return Entries;
}

bool UQuestManagerSubsystem::DoStartQuestline(const FQuestToDo& Item)
{
	const FQuestObjectiveActivationParams& Params = Item.Context.IncomingParams;

	// A questline's start can be called off like a Quest's: see DoStart.
	const bool bCalledOff = EndedSince(Item.Since, nullptr, Item.Tag);

	if (!Item.Tag.IsValid() && Item.Stage < 5) return true;   // nothing to announce it under

	switch (Item.Stage)
	{
	case 0:
		// Activated and Started go out together, because a questline has no giver. The prerequisite status is empty, because it has no
		// prerequisites either. Those belong to the content inside it.
		if (QuestSignalSubsystem) QuestSignalSubsystem->PublishMessage(Item.Tag, FQuestActivatedEvent(Item.Tag, Item.Payload, FQuestPrereqStatus{}));
		return true;

	case 1:
		// It started, even if a subscriber to ACTIVATED ended it, so a later Start Questline skips it like any other.
		MarkQuestStarted(Item.Tag);
		return true;

	case 2:
		// An outcome that Resolve Quest stored before the questline was started completes it below instead, and nothing in it runs.
		if (!bCalledOff && !StoredOutcomes.Contains(Item.Tag) && QuestSignalSubsystem)
		{
			QuestSignalSubsystem->PublishMessage(Item.Tag, FQuestStartedEvent(Item.Tag, Item.Payload, nullptr));
		}
		return true;

	case 3:
		if (bCalledOff)
		{
			UE_LOG(LogSimpleQuestActivation, Log,
				TEXT("DoStartQuestline: '%s' was ended while it was starting, so that start goes no further."), *Item.Tag.ToString());
			return true;
		}
		{
			// Deactivated can be left from an earlier run. With both facts there, the next time the questline is ended would look like one
			// that everybody has heard about already.
			const FScopedFactChanges Together(WorldState);
			RemoveStateFactAcrossPerspectives(Item.Tag, EQuestStateLeaf::Deactivated);
			AddStateFactAcrossPerspectives(Item.Tag, EQuestStateLeaf::Live);
		}
		return true;

	case 4:
		if (QuestStateSubsystem)
		{
			QuestStateSubsystem->PublishEntryRecorded(Item.Tag, Params.OriginTag, FGameplayTag(), Item.Time, Params.OriginatingEventID);
		}
		return true;

	case 5:
	{
		FQuestDeferredCompletion Stored;
		if (Item.Tag.IsValid() && StoredOutcomes.RemoveAndCopyValue(Item.Tag, Stored))
		{
			CompleteFromOutside(Item.Tag, Stored.OutcomeTag, Stored.CallerParams, Stored.bForced);
			return false;
		}

		const UQuestlineGraph* Graph = Item.Graph.Get();
		if (!Graph) return false;
		UE_LOG(LogSimpleQuestActivation, Log, TEXT("DoStartQuestline: '%s' - firing %d entry tag(s) (CustomData %s, Instigator %s)"),
			*Graph->GetName(),
			Graph->GetEntryNodeTags().Num(),
			Params.CustomData.IsValid() ? TEXT("populated") : TEXT("empty"),
			Params.Instigator.IsValid() ? *Params.Instigator->GetName() : TEXT("null"));

		TArray<FQuestToDo> Entries;
		for (const FName& EntryTagName : Graph->GetEntryNodeTags())
		{
			FQuestToDo& Next = Entries.Add_GetRef(MakeFollowWire(EntryTagName, nullptr, Item.Since, EQuestActivationProvenance::InitialEntry));
			Next.Tag = Item.Tag;
			Next.bIsEntry = true;

			// What the caller passed goes to each Step the questline starts with, as it does with Activate Quest and a give.
			Next.bStamps = Next.Node && Next.Node->IsStepNode();
			Next.Context.IncomingParams = Params;
		}
		DoNext(Entries);
		return true;
	}

	default:
		return false;
	}
}

/*----------------------------------------------------------------------------------------------------------------*
 * Deactivations
 *----------------------------------------------------------------------------------------------------------------*/

bool UQuestManagerSubsystem::DoDeactivate(const FQuestToDo& Item)
{
	const UQuestNodeBase* Node = Item.Node;
	const bool bIsRunEnding = Item.DeactivationSource == EDeactivationSource::RunEnded;

	switch (Item.Stage)
	{
	case 0:
		if (Item.bEndsInside)
		{
			// A save made during this ends whatever is still running when it is loaded, so until this is done, it is what comes next.
			ToDo[RunningToDo].Stage = 0;
			EndEverythingInside(Item.Tag);
			ToDo[RunningToDo].Stage = 1;
			return true;
		}
		if (Item.bWiresDecide)
		{
			// The Deactivate inputs its Deactivated output is wired to, on the Quest node and on the Start node inside it. They are done
			// before the next stage, which looks at what they left running.
			DoNext(MakeDeactivationFollowers(Item.Tag, Item.DeactivationSource, Item.Since, false));
			return true;
		}

		// Interrupts a Step's objective, whose cleanup is game code.
		if (Node && FQuestLifecycleQuery::IsLive(WorldState, Item.Tag)) Node->DeactivateInternal(MakeNodeCall(), Item.Tag);
		return true;

	case 1:
	{
		if (Item.bWiresDecide)
		{
			// *** NOBODY IS TOLD A QUEST WAS DEACTIVATED WHILE SOMETHING INSIDE IT IS RUNNING. *** Its Live follows from what is inside, so
			// it would be Live and Deactivated at once, in every save made from here on. The request is in the log and nowhere else.
			// The Steps that keep it Live, by the rule its Live is derived with: running, or offered by a giver.
			TArray<FString> Running;
			for (const UQuestNodeBase* Inside : GatherEverythingInside(Item.Tag))
			{
				const FGameplayTag InsideTag = Inside->GetContextualTag();
				if (Inside->IsStepNode() && FQuestLifecycleQuery::HasActiveLifecycle(WorldState, InsideTag)) Running.Add(InsideTag.ToString());
			}
			if (!Running.IsEmpty())
			{
				UE_LOG(LogSimpleQuestActivation, Log,
					TEXT("DoDeactivate: '%s' was asked to deactivate and was kept running by what is still running or offered inside it: %s. ")
					TEXT("Wire its Deactivated output to their Deactivate inputs, or deactivate it with Deactivate Inner Graphs."),
					*Item.Tag.ToString(), *FString::Join(Running, TEXT(", ")));

				// What its Deactivated output activates still happens: the graph was sent the deactivation, and this is its answer.
				DoNext(MakeDeactivationFollowers(Item.Tag, Item.DeactivationSource, Item.Since, true, false));
				ToDo[RunningToDo].Stage = 5;
				return true;
			}

			NoteEnded(Item.Tag);
			RecentGiverActors.Remove(Item.Tag);
			ClearEnablementWatch(Item.Tag);
			if (Node) Node->DeactivateInternal(MakeNodeCall(), Item.Tag);   // if it was waiting on its prerequisites to start again
		}

		const FScopedFactChanges Together(WorldState);

		// RegisteredGiverQuestTags stays as it is: it says the quest has a giver, so the next activation is offered again. The offer
		// itself ends here, so the record stops saying a giver made one.
		if (FQuestLifecycleQuery::IsPendingGiver(WorldState, Item.Tag))
		{
			ClearQuestPendingGiver(Item.Tag);
			if (Node) RecordOf(*Node).bWasGiverGated = false;
		}
		if (FQuestLifecycleQuery::IsLive(WorldState, Item.Tag))
		{
			// A Quest's Live follows from the Steps inside it, and goes when the last of them does.
			if (!Node || !Node->IsContainerNode()) RemoveStateFactAcrossPerspectives(Item.Tag, EQuestStateLeaf::Live);
			UnwireStepTriggerSubscriptions(Item.Tag);
		}

		// Whether or not it was Live, because an offered Step can hold a completion too, and it keeps its containers and its questline Live
		// just as a running one does.
		DropDeferredCompletion(Item.Tag);
		StoredOutcomes.Remove(Item.Tag);   // its activation was about to use this
		if (const UQuestStep* Step = Cast<UQuestStep>(Node)) DeriveAllAncestorContainersForStep(Step);

		if (!Item.bSaysNothing) AddStateFactAcrossPerspectives(Item.Tag, EQuestStateLeaf::Deactivated);
		UnfinishedRuns.Remove(Item.Tag);
		return true;
	}

	case 2:
		if (!Item.bSaysNothing && QuestSignalSubsystem)
		{
			const FQuestDeactivatedEvent Event(Item.Tag, Item.DeactivationSource, Item.Payload);
			if (Node) FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, Event);
			else      QuestSignalSubsystem->PublishMessage(Item.Tag, Event);
		}
		return true;

	case 3:
		// Trigger-side, for Steps only, as nothing else has Trigger components. Nothing fired, so there is no outcome and no context.
		if (!Item.bSaysNothing && QuestSignalSubsystem && Node && Node->IsStepNode())
		{
			FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node,
				FQuestTriggerDeactivatedEvent(Item.Tag, EQuestTriggerEndReason::Interrupted, FGameplayTag(), FQuestObjectiveTriggerContext()));
		}
		return true;

	case 4:
		// A run ending is a teardown, not a gameplay transition: nothing wired to a Deactivated output fires for it, and it relays nothing,
		// because it reaches every node of the run itself. The same goes for a Quest whose inside was ended with it. A Quest whose graph
		// decides has passed the deactivation on already, in stage 0.
		if (!bIsRunEnding && !Item.bEndsInside)
		{
			DoNext(MakeDeactivationFollowers(Item.Tag, Item.DeactivationSource, Item.Since, !Item.bSaysNothing, !Item.bWiresDecide));
		}
		return !bIsRunEnding;

	default:
		return false;
	}
}

TArray<FQuestToDo> UQuestManagerSubsystem::MakeDeactivationFollowers(const FGameplayTag QuestTag, const EDeactivationSource Source, const int32 Since, const bool bWasActive,
	const bool bPassesItOn) const
{
	const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());

	// A questline that was started on its own has no node. What its Start node's Deactivated output is wired to is on the asset.
	const UQuestlineGraph* Graph = Node ? nullptr : LiveGraphsByIdentity.FindRef(QuestTag).Get();
	const TArray<FName> ToActivate   = Node ? Node->GetNextNodesOnDeactivation().Array()             : Graph ? Graph->GetEntryDeactivatedActivateTags()   : TArray<FName>();
	const TArray<FName> ToDeactivate = Node ? Node->GetNextNodesToDeactivateOnDeactivation().Array() : Graph ? Graph->GetEntryDeactivatedDeactivateTags() : TArray<FName>();

	TArray<FQuestToDo> Followers;

	// Only a quest that was active has been deactivated. One that wasn't passes the deactivation on and starts nothing.
	if (bWasActive)
	{
		for (const FName& DestTagName : ToActivate)
		{
			Followers.Add(MakeFollowWire(DestTagName, Node, Since, EQuestActivationProvenance::DeactivationCascade));
		}
	}
	if (bPassesItOn) MakeDeactivations(ToDeactivate, Node, QuestTag, Source, Since, Followers);

	if (!Followers.IsEmpty())
	{
		UE_LOG(LogSimpleQuestActivation, Log, TEXT("MakeDeactivationFollowers: '%s' - activating %d, passing the deactivation on to %d"),
			*QuestTag.ToString(), bWasActive ? ToActivate.Num() : 0, bPassesItOn ? ToDeactivate.Num() : 0);
	}
	return Followers;
}

/*----------------------------------------------------------------------------------------------------------------*
 * Blocks
 *----------------------------------------------------------------------------------------------------------------*/

bool UQuestManagerSubsystem::DoBlock(const FQuestToDo& Item)
{
	if (Item.Stage == 0)
	{
		// *** EVERY BLOCK IS WRITTEN BEFORE ANY OF THEM IS PUBLISHED. *** A subscriber to the first BLOCKED then finds everything Blocked.
		const FScopedFactChanges Together(WorldState);
		for (const FGameplayTag& Target : Item.Targets) AddStateFactAcrossPerspectives(Target, EQuestStateLeaf::Blocked);
		return true;
	}

	// Two stages for each target.
	const int32 Index = (Item.Stage - 1) / 2;
	if (Item.Targets.IsValidIndex(Index))
	{
		const FGameplayTag Target = Item.Targets[Index];
		if (!FQuestLifecycleQuery::IsBlocked(WorldState, Target)) return true;   // a subscriber to an earlier BLOCKED has cleared this one

		if ((Item.Stage - 1) % 2 == 0)
		{
			UE_LOG(LogSimpleQuestActivation, Log, TEXT("DoBlock: '%s' is Blocked, publishing FQuestBlockedEvent (source=%s)"),
				*Target.ToString(), LexToString(Item.DeactivationSource));
			FQuestPublish::OnAllTagsForRequest(QuestSignalSubsystem, Target, LoadedNodeInstances, FQuestBlockedEvent(Target, Item.DeactivationSource, Item.Payload));
		}
		else
		{
			// An offered quest can't be given while Blocked, so it stops being Enabled. Subscribers hear BLOCKED, then DISABLED.
			ReevaluateEnablementWatch(Target);
		}
		return true;
	}

	// Whether or not it was Blocked already. Deactivating a quest that isn't active says nothing.
	if (Item.bAlsoDeactivates && Item.Stage == 1 + 2 * Item.Targets.Num() && QuestSignalSubsystem)
	{
		QuestSignalSubsystem->PublishMessage(Tag_Channel_QuestDeactivateRequest,
			FQuestDeactivateRequestEvent(Item.Tag, Item.DeactivationSource, Item.Payload, Item.bEndsInside));
		return true;
	}
	return false;
}

bool UQuestManagerSubsystem::DoUnblock(const FQuestToDo& Item)
{
	const int32 Count = Item.Targets.Num();
	if (Item.Stage == 0)
	{
		// *** EVERY BLOCK IS CLEARED BEFORE ANYTHING REACTS TO IT. *** Clearing one Step can complete it on the spot, and what comes next starts
		// right then. If that were still Blocked, it would refuse for good, because Block never defers. Deactivated isn't cleared: the
		// target's next activation does that.
		const FScopedFactChanges Together(WorldState);
		for (const FGameplayTag& Target : Item.Targets) RemoveStateFactAcrossPerspectives(Target, EQuestStateLeaf::Blocked);
		return Count > 0;
	}

	if (Item.Stage <= Count)
	{
		const FGameplayTag Target = Item.Targets[Item.Stage - 1];
		if (FQuestLifecycleQuery::IsBlocked(WorldState, Target)) return true;   // a subscriber to an earlier UNBLOCKED has Blocked this one again

		UE_LOG(LogSimpleQuestActivation, Log, TEXT("DoUnblock: '%s' is no longer Blocked, publishing FQuestUnblockedEvent (source=%s)"),
			*Target.ToString(), LexToString(Item.DeactivationSource));
		FQuestPublish::OnAllTagsForRequest(QuestSignalSubsystem, Target, LoadedNodeInstances, FQuestUnblockedEvent(Target, Item.DeactivationSource, Item.Payload));
		return true;
	}

	// Now whatever the block was the last thing holding back, which nothing else is coming to wake. Each of these checks the block again for
	// itself, so it doesn't matter if a subscriber above has Blocked something. Two stages for each target.
	const int32 Step = Item.Stage - Count - 1;
	if (Item.Targets.IsValidIndex(Step / 2))
	{
		const FGameplayTag Target = Item.Targets[Step / 2];
		if (Step % 2 == 0)
		{
			// An offered quest can be given again: ENABLED. Publishes nothing for a running Step, whose prerequisites a block never changes.
			ReevaluateEnablementWatch(Target);
			return true;
		}
		// A Quest whose prerequisites were met while it was Blocked starts now.
		const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(Target.GetTagName());
		if (Node && IsAwaitingPrerequisite(Node)) Node->TryActivateDeferred(MakeNodeCall());
		return true;
	}

	// Completions that had already been accepted go through, if their prerequisites hold too. A save made during this looks through them
	// again, so until this is done, it is what comes next.
	ToDo[RunningToDo].Stage = Item.Stage;
	TryFireAllDeferredCompletions();
	return false;
}

void UQuestManagerSubsystem::ForwardFromGroup(const FQuestToDo& Item)
{
	// The signal reaches every Listener before any of them activates what it leads to. So a save made further down the first one's chain
	// has the others on the list.
	if (RunningToDo != INDEX_NONE && Cast<UActivationGroupSetterNode>(ToDo[RunningToDo].Node.Get())) DoNext({ Item });
	else WorkThrough({ Item });
}

/*----------------------------------------------------------------------------------------------------------------*
 * Saving and loading
 *----------------------------------------------------------------------------------------------------------------*/

bool UQuestManagerSubsystem::IsStillToBeTold(const FGameplayTag QuestTag, const EQuestLifecycleEventType EventType) const
{
	if (EventType == EQuestLifecycleEventType::Enabled)
	{
		// An offered quest that is watched knows what subscribers were told last. One that is still to be restored has that in its saved state.
		if (const FEnablementWatch* Watch = EnablementWatches.Find(QuestTag)) return !Watch->bLastKnownEnabled;
		for (const TPair<FGuid, FQuestToDoNodeState>& Pair : PendingToDo.Nodes)
		{
			if (Pair.Value.OfferedTag == QuestTag) return !Pair.Value.bToldEnabled;
		}
	}

	// The stages between the one that writes the fact and the one that publishes the event. Before those, world state still has whatever
	// was there from an earlier run, which was told long ago.
	const auto StillTells = [&](const FQuestToDo& Item)
	{
		if (StateReplacedAt > Item.Since) return false;   // a new game or a load has called it off
		const auto IsBetween = [&Item](const int32 First, const int32 Last) { return Item.Stage >= First && Item.Stage <= Last; };
		if (Item.Kind == EQuestToDoKind::Block)
		{
			const int32 Index = Item.bBlocks && EventType == EQuestLifecycleEventType::Blocked ? Item.Targets.Find(QuestTag) : INDEX_NONE;
			return Index != INDEX_NONE && IsBetween(1, 1 + 2 * Index);
		}
		if (Item.Tag != QuestTag) return false;

		switch (EventType)
		{
		case EQuestLifecycleEventType::Activated:
			return (Item.Kind == EQuestToDoKind::Offer && IsBetween(1, 1))
				|| (Item.Kind == EQuestToDoKind::Start && !Item.bIsReentry && !Item.bWasOffered && IsBetween(1, 1));
		case EQuestLifecycleEventType::Enabled:
			return Item.Kind == EQuestToDoKind::Offer && IsBetween(1, 2);
		case EQuestLifecycleEventType::Started:
			return (Item.Kind == EQuestToDoKind::Start && !Item.bIsReentry && IsBetween(1, 4)) || (Item.Kind == EQuestToDoKind::StartQuestline && IsBetween(2, 2));
		case EQuestLifecycleEventType::Completed:
			return (Item.Kind == EQuestToDoKind::Complete && !Item.bSaysNothing && IsBetween(1, 2))
				|| (Item.Kind == EQuestToDoKind::CompleteQuestline && IsBetween(2, 2));
		case EQuestLifecycleEventType::Deactivated:
			return Item.Kind == EQuestToDoKind::Deactivate && !Item.bSaysNothing && IsBetween(2, 2);
		default:
			return false;
		}
	};
	return ToDo.ContainsByPredicate(StillTells) || PendingToDo.Items.ContainsByPredicate(StillTells);
}

bool UQuestManagerSubsystem::IsWaitingForRestore(const UQuestNodeBase* Node) const
{
	if (NodesToRestore.Contains(Node)) return true;
	if (PendingRestoreGraphs.IsEmpty() && GraphsBeingRestored.IsEmpty()) return false;
	const FSoftObjectPath Path(Node->GetTypedOuter<UQuestlineGraph>());
	return PendingRestoreGraphs.Contains(Path) || GraphsBeingRestored.Contains(Path);
}

TArray<FSoftObjectPath> UQuestManagerSubsystem::GetGraphsToSave() const
{
	TSet<FSoftObjectPath> Paths = GetKnownLoadedGraphPaths();
	Paths.Append(PendingRestoreGraphs);
	Paths.Append(GraphsBeingRestored);
	return Paths.Array();
}

void UQuestManagerSubsystem::CaptureToDo(FQuestToDoList& Out) const
{
	const auto Save = [this, &Out](const FQuestToDo& Item)
	{
		// From before a new game or a load, so there is nothing left of it to do.
		if (StateReplacedAt > Item.Since) return;

		// These two say what a load does with the nodes that are waiting and the outcomes that are kept, and both of those are saved.
		if (Item.Kind == EQuestToDoKind::Wake || Item.Kind == EQuestToDoKind::UseOutcome) return;

		// Something ended the Step while its objective was finishing, and decided how it ends.
		const UQuestStep* Step = Cast<UQuestStep>(Item.Node);
		const bool bInterrupted = Step && ReadRecord(*Step).TimesInterrupted != Item.TimesInterrupted;
		if (bInterrupted && Item.Kind == EQuestToDoKind::FinishObjective) return;

		FQuestToDo& Saved = Out.Items.Add_GetRef(Item);
		Saved.Since -= StateReplacedAt;
		Saved.bWasInterrupted |= bInterrupted;
		if (Item.Node) Saved.NodeGuid = Item.Node->GetQuestGuid();
		if (Item.From) Saved.FromGuid = Item.From->GetQuestGuid();
		Saved.Node = nullptr;   // a save that is kept in memory is no different from one in a file
		Saved.From = nullptr;
		Saved.TimesInterrupted = 0;
		Saved.TriggeredActor = Item.Payload.CompletionTrigger.TriggeredActor.Get();
		Saved.Payload.CompletionTrigger.TriggeredActor = nullptr;

		for (const UQuestNodeBase* Node : { Item.Node.Get(), Item.From.Get(), LoadedNodeInstances.FindRef(Item.Tag.GetTagName()).Get() })
		{
			if (const UQuestlineGraph* Graph = Node ? Node->GetTypedOuter<UQuestlineGraph>() : nullptr) Out.Graphs.AddUnique(FSoftObjectPath(Graph));
		}
		if (const UQuestlineGraph* Graph = LiveGraphsByIdentity.FindRef(Item.Tag).Get()) Out.Graphs.AddUnique(FSoftObjectPath(Graph));
	};

	// The last one is done first, so this goes from what comes last. What a hold keeps back carries on after everything that is under way,
	// because a load lets go of every hold.
	for (const TPair<int32, FQuestToDo>& Loading : LoadingQuestlines) Save(Loading.Value);
	for (int32 i = ParkedActivations.Num() - 1; i >= 0; --i) Save(ParkedActivations[i]);
	for (const FQuestToDo& Item : PendingToDo.Items) Save(Item);
	for (const FQuestToDo& Item : ToDo) Save(Item);
	for (const FSoftObjectPath& Path : PendingToDo.Graphs) Out.Graphs.AddUnique(Path);

	TSet<const UQuestNodeBase*> Seen;
	for (const TPair<FName, TObjectPtr<const UQuestNodeBase>>& Pair : LoadedNodeInstances)
	{
		const UQuestNodeBase* Node = Pair.Value;
		bool bSeen = false;
		if (Node) Seen.Add(Node, &bSeen);
		if (!Node || bSeen || !Node->GetQuestGuid().IsValid() || IsWaitingForRestore(Node)) continue;
		Out.Nodes.Add(Node->GetQuestGuid(), DescribeNode(Node));
	}
	Out.Nodes.Append(PendingToDo.Nodes);

	// What ended, and which completions have been answered to, only matters to something that is under way.
	const bool bUnderWay = !Out.Items.IsEmpty();
	const auto SinceLoad = [this, bUnderWay](const int32 At) { return bUnderWay ? FMath::Max(At - StateReplacedAt, 0) : 0; };
	Out.StartsAndEndingsSoFar = SinceLoad(StartsAndEndingsSoFar);
	for (const TPair<FGameplayTag, int32>& Questline : QuestlineEndedAt)
	{
		if (const int32 At = SinceLoad(Questline.Value)) Out.QuestlineEndedAt.Add(Questline.Key, At);
	}
	for (auto It = Out.Nodes.CreateIterator(); It; ++It)
	{
		FQuestToDoNodeState& State = It.Value();
		State.StartedAt = SinceLoad(State.StartedAt);
		State.EndedAt = SinceLoad(State.EndedAt);
		State.RunEndedAt = SinceLoad(State.RunEndedAt);
		if (!bUnderWay) State.HandledEvents.Reset();
		const bool bSaysSomething = State.StartedAt > 0 || State.EndedAt > 0 || State.RunEndedAt > 0 || !State.HandledEvents.IsEmpty()
			|| !State.Arrivals.IsEmpty() || State.bWasGiverGated || State.bNoObjective || State.bNotWatched || State.bTellsLater;
		if (!bSaysSomething) It.RemoveCurrent();
	}
}

FQuestToDoNodeState UQuestManagerSubsystem::DescribeNode(const UQuestNodeBase* Node) const
{
	// What the record keeps current is copied. The rest is worked out here, as a save is made.
	FQuestToDoNodeState State;
	const FQuestToDoNodeState& Record = ReadRecord(*Node);
	State.StartedAt = Record.StartedAt;
	State.EndedAt = Record.EndedAt;
	State.RunEndedAt = Record.RunEndedAt;
	State.bWasGiverGated = Record.bWasGiverGated;
	State.HandledEvents = Record.HandledEvents;

	const FGameplayTag Tag = Node->GetContextualTag();
	if (!Tag.IsValid()) return State;

	// The record's queue is saved for a Quest that waits on its prerequisites. One that waits for its giver has the activation it was
	// offered with instead.
	const bool bOffered = FQuestLifecycleQuery::IsPendingGiver(WorldState, Tag);
	if (Node->IsA<UQuest>() && IsAwaitingPrerequisite(Node)) State.Arrivals = Record.Arrivals;
	else if (bOffered) State.Arrivals.Add(Record.Pending);
	if (bOffered) State.OfferedTag = Tag;

	const UQuestStep* Step = Cast<UQuestStep>(Node);
	const bool bRunning = Step && FQuestLifecycleQuery::IsLive(WorldState, Tag);
	if (bRunning)
	{
		const UQuestObjective* Objective = ReadRecord(*Step).Objective;
		State.bNoObjective = !Objective || Objective->HasCompleted() || Objective->GetDeactivationReason() != EQuestObjectiveDeactivationReason::Unspecified;
	}

	if (bOffered || (bRunning && !Node->PrerequisiteExpression.IsAlways()))
	{
		const FEnablementWatch* Watch = EnablementWatches.Find(Tag);
		State.bNotWatched = !Watch;
		if (Watch)
		{
			const bool bSatisfied = Node->PrerequisiteExpression.EvaluateWithLeafStatus(WorldState, QuestStateSubsystem).bSatisfied;
			const bool bEnabled = bOffered && bSatisfied && !FQuestLifecycleQuery::IsBlocked(WorldState, Tag);
			State.bToldSatisfied = Watch->bLastKnownSatisfied;
			State.bToldEnabled = Watch->bLastKnownEnabled;
			State.bTellsLater = State.bToldSatisfied != bSatisfied || State.bToldEnabled != bEnabled;
		}
	}
	return State;
}

FQuestToDoNodeState UQuestManagerSubsystem::TakeSavedState(const UQuestNodeBase* Node)
{
	FQuestToDoNodeState State;
	if (!PendingToDo.Nodes.RemoveAndCopyValue(Node->GetQuestGuid(), State)) return State;

	FQuestToDoNodeState& Record = RecordOf(*Node);
	Record.StartedAt = FMath::Max(Record.StartedAt, State.StartedAt);
	Record.EndedAt = FMath::Max(Record.EndedAt, State.EndedAt);
	Record.RunEndedAt = FMath::Max(Record.RunEndedAt, State.RunEndedAt);
	Record.bWasGiverGated |= State.bWasGiverGated;
	for (const FOriginatingEventID& Answered : State.HandledEvents) Record.HandledEvents.AddUnique(Answered);
	return State;
}

void UQuestManagerSubsystem::CarryOnIfRestored()
{
	if (PendingToDo.Items.IsEmpty() || !NodesToRestore.IsEmpty()) return;

	// What is left to do can reach any questline, so everything that RestorePendingGraphs brings back comes first. A game that restores its
	// questlines one at a time might leave some out, so then this only waits for the ones that the list names.
	if (!GraphsBeingRestored.IsEmpty() || (!PendingRestoreGraphs.IsEmpty() && !PendingToDo.Graphs.IsEmpty())) return;

	TMap<FGuid, FName> KeysByGuid;
	for (const TPair<FName, TObjectPtr<const UQuestNodeBase>>& Pair : LoadedNodeInstances)
	{
		if (!Pair.Value) continue;
		const FGameplayTag Tag = Pair.Value->GetContextualTag();
		KeysByGuid.Add(Pair.Value->GetQuestGuid(), Tag.IsValid() ? Tag.GetTagName() : Pair.Key);
	}

	TArray<FQuestToDo> Items = MoveTemp(PendingToDo.Items);
	PendingToDo.Items.Reset();
	PendingToDo.Graphs.Reset();

	UE_LOG(LogSimpleQuestActivation, Log, TEXT("CarryOnIfRestored: carrying on with %d thing(s) that were still to come"), Items.Num());
	const int32 Before = ToDo.Num();
	for (FQuestToDo& Item : Items)
	{
		if (FindNodesOf(Item, KeysByGuid)) ToDo.Add(Item);
		else UE_LOG(LogSimpleQuestActivation, Warning,
			TEXT("CarryOnIfRestored: %s '%s' was still to come when the game was saved, but its node isn't there any more; skipped"),
			*UEnum::GetValueAsString(Item.Kind), *Item.Tag.ToString());
	}
	WorkDownTo(Before);
}

bool UQuestManagerSubsystem::FindNodesOf(FQuestToDo& Item, const TMap<FGuid, FName>& KeysByGuid) const
{
	const auto Find = [&](const FGuid& Guid, TObjectPtr<const UQuestNodeBase>& Node) -> FName
	{
		const FName Key = Guid.IsValid() ? KeysByGuid.FindRef(Guid) : FName();
		if (!Node && !Key.IsNone()) Node = LoadedNodeInstances.FindRef(Key);
		return Key;
	};
	const FName Key = Find(Item.NodeGuid, Item.Node);
	Find(Item.FromGuid, Item.From);
	if ((Item.NodeGuid.IsValid() && !Item.Node) || (Item.FromGuid.IsValid() && !Item.From)) return false;

	if (!Key.IsNone()) Item.NodeTagName = Key;
	if (Item.SourceTagName != NAME_None && Item.Context.IncomingParams.OriginTag.IsValid()) Item.SourceTagName = Item.Context.IncomingParams.OriginTag.GetTagName();
	if (const UQuestStep* Step = Cast<UQuestStep>(Item.Node)) Item.TimesInterrupted = ReadRecord(*Step).TimesInterrupted;
	if (!Item.TriggeredActor.IsNull()) Item.Payload.CompletionTrigger.TriggeredActor = Item.TriggeredActor.Get();
	return true;
}

void UQuestManagerSubsystem::WakeRestored(const UQuestNodeBase* Node, const int32 Since)
{
	const FGameplayTag Tag = Node->GetContextualTag();
	if (!IsAwaitingPrerequisite(Node))
	{
		// The asset can have lost these prerequisites since the save was made.
		if (Node->PrerequisiteExpression.IsAlways() && !EndedSince(Since, Node, Tag) && !FQuestLifecycleQuery::HasActiveLifecycle(WorldState, Tag))
		{
			Node->Activate(MakeNodeCall(), Tag, false);
		}
		return;
	}

	// It may only have been waiting for a block that is being cleared. Then it starts when the rest of that is done.
	const bool bUnblockedLater = ToDo.ContainsByPredicate([Tag](const FQuestToDo& Item)
	{
		const int32 Index = Item.Kind == EQuestToDoKind::Block && !Item.bBlocks ? Item.Targets.Find(Tag) : INDEX_NONE;
		return Index != INDEX_NONE && Item.Stage <= Item.Targets.Num() + 2 * Index + 2;
	});
	if (!bUnblockedLater) Node->TryActivateDeferred(MakeNodeCall());
}

void UQuestManagerSubsystem::UseRestoredOutcome(const UQuestNodeBase* Node, const FGameplayTag QuestTag)
{
	FQuestDeferredCompletion Completion;
	if (!StoredOutcomes.RemoveAndCopyValue(QuestTag, Completion)) return;

	// A block that is being cleared goes through every completion that waits, as the last thing it does.
	const bool bUnblockedLater = ToDo.ContainsByPredicate([](const FQuestToDo& Item) { return Item.Kind == EQuestToDoKind::Block && !Item.bBlocks; });
	if (Completion.Source == EQuestResolutionSource::External && !bUnblockedLater)
	{
		ResolveActiveQuest(QuestTag, Completion);
		return;
	}

	DeferChainToNextNodes(QuestTag, Completion);
	if (const UQuestStep* Step = Cast<UQuestStep>(Node)) Step->InterruptObjective(MakeNodeCall());   // an older save doesn't say that the objective had finished
	if (!bUnblockedLater) TryFireDeferredCompletion(QuestTag);
}

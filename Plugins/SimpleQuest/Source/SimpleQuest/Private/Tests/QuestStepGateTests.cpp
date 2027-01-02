// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Engine/WorldInitializationValues.h"
#include "GameFramework/Actor.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "SimpleQuestLog.h"
#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "Components/QuestGiverComponent.h"
#include "Components/QuestTriggerComponent.h"
#include "Events/QuestActivationRequestEvent.h"
#include "Events/QuestBlockRequestEvent.h"
#include "Events/QuestClearBlockRequestEvent.h"
#include "Events/QuestDeactivateRequestEvent.h"
#include "Events/QuestGivenEvent.h"
#include "Events/QuestGiverRegisteredEvent.h"
#include "Events/QuestResolveRequestEvent.h"
#include "Events/QuestTriggerFiredEvent.h"
#include "Quests/Quest.h"
#include "Quests/QuestPrereqRuleNode.h"
#include "Quests/QuestStep.h"
#include "Quests/QuestlineGraph.h"
#include "Quests/Types/QuestAdvancementHold.h"
#include "Quests/Types/QuestOutcomeTags.h"
#include "Quests/Types/QuestStepEnums.h"
#include "Rewards/Modifiers/GrantOnceModifier.h"
#include "Rewards/Modifiers/RequireFactModifier.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Tests/QuestStepGateTestTypes.h"
#include "Utilities/QuestCatchUpFanout.h"
#include "Utilities/QuestLifecycleQuery.h"
#include "Utilities/QuestTagComposer.h"
#include "Utilities/ScopedFixtureGameplayTags.h"

/**
 * Friend shim, declared on UQuestManagerSubsystem, UQuestlineGraph, UQuest, UQuestStep, and the utility node in QuestStepGateTestTypes.h.
 * The tests build their questline in code
 * instead of compiling an asset, so this writes the fields the compiler writes and hands the graph to the registration a
 * loaded questline goes through. Everything after that - starts, gives, facts, blocks - travels the bus.
 */
class FQuestStepGateTestAccess
{
public:
	static void SetIdentity(UQuestlineGraph* Graph, const FGameplayTag Identity) { Graph->CompiledIdentityTag = Identity.GetTagName(); }
	static void AddNode(UQuestlineGraph* Graph, const FGameplayTag NodeTag, UQuestNodeBase* Node)
	{
		Graph->CompiledNodes.Add(NodeTag.GetTagName(), Node);
	}

	/** Wires one outcome of a Step or a Quest to another's Activate input, as the compiler does for a wire drawn between them. */
	template <typename TNode>
	static void WireOutcome(TNode* From, const FGameplayTag Outcome, const FGameplayTag To)
	{
		From->NextNodesByPath.FindOrAdd(Outcome.GetTagName()).NodeTags.Add(To.GetTagName());
	}

	/** The same, to a utility node, which has a key instead of a tag. */
	template <typename TNode>
	static void WireOutcome(TNode* From, const FGameplayTag Outcome, const FName UtilityKey)
	{
		From->NextNodesByPath.FindOrAdd(Outcome.GetTagName()).NodeTags.Add(UtilityKey);
	}

	/** Wires a Step's Deactivated output to another node's Activate input. */
	static void WireDeactivated(UQuestStep* From, const FGameplayTag To)   { From->NextNodesOnDeactivation.Add(To.GetTagName()); }
	static void WireDeactivated(UQuestStep* From, const FName UtilityKey)  { From->NextNodesOnDeactivation.Add(UtilityKey); }

	/** Wires a Step's Deactivated output to another node's Deactivate input. */
	static void WireDeactivatedToDeactivate(UQuestStep* From, const FGameplayTag To)
	{
		From->NextNodesToDeactivateOnDeactivation.Add(To.GetTagName());
	}

	/** Wires an output to another node's Deactivate input: one outcome of a Step, and a utility node's Forward output. */
	static void WireOutcomeToDeactivate(UQuestStep* From, const FGameplayTag Outcome, const FGameplayTag To)
	{
		From->NextNodesToDeactivateByPath.FindOrAdd(Outcome.GetTagName()).NodeTags.Add(To.GetTagName());
	}
	static void WireForwardToDeactivate(UQuestStepGateTestUtility* From, const FGameplayTag To)
	{
		From->NextNodesToDeactivateOnForward.Add(To.GetTagName());
	}

	/** Has the questline start this node when it is deactivated, as a wire from its Entry node's Deactivated output does. */
	static void WireEntryDeactivated(UQuestlineGraph* Graph, const FGameplayTag To)  { Graph->EntryDeactivatedActivateTags.Add(To.GetTagName()); }
	static void WireEntryDeactivated(UQuestlineGraph* Graph, const FName UtilityKey) { Graph->EntryDeactivatedActivateTags.Add(UtilityKey); }

	/** Has the questline deactivate this node when it is deactivated itself. */
	static void WireEntryDeactivatedToDeactivate(UQuestlineGraph* Graph, const FGameplayTag To)
	{
		Graph->EntryDeactivatedDeactivateTags.Add(To.GetTagName());
	}

	/** Wires one outcome of a Step to the exit of the Quest it is in, so the Quest completes with that outcome too. */
	static void WireExit(UQuestStep* From, const FGameplayTag Outcome, const FGameplayTag QuestTag)
	{
		FQuestBoundaryCompletion& Exit = From->NextNodesByPath.FindOrAdd(Outcome.GetTagName()).BoundaryCompletions.AddDefaulted_GetRef();
		Exit.WrapperTagName = QuestTag.GetTagName();
		Exit.OutcomeTag     = Outcome;
	}

	/** Wires one outcome of a Step to an exit of the questline itself, so the questline completes with that outcome too. */
	static void WireQuestlineExit(UQuestStep* From, const FGameplayTag Outcome, const FGameplayTag Identity)
	{
		FQuestGraphResolution& Exit = From->NextNodesByPath.FindOrAdd(Outcome.GetTagName()).ResolvedGraphs.AddDefaulted_GetRef();
		Exit.GraphTag   = Identity;
		Exit.OutcomeTag = Outcome;
	}

	/** The same two for a Quest, whose outcome can reach the exit of the Quest it is in. */
	static void WireExit(UQuest* From, const FGameplayTag Outcome, const FGameplayTag QuestTag)
	{
		FQuestBoundaryCompletion& Exit = From->NextNodesByPath.FindOrAdd(Outcome.GetTagName()).BoundaryCompletions.AddDefaulted_GetRef();
		Exit.WrapperTagName = QuestTag.GetTagName();
		Exit.OutcomeTag     = Outcome;
	}
	static void WireQuestlineExit(UQuest* From, const FGameplayTag Outcome, const FGameplayTag Identity)
	{
		FQuestGraphResolution& Exit = From->NextNodesByPath.FindOrAdd(Outcome.GetTagName()).ResolvedGraphs.AddDefaulted_GetRef();
		Exit.GraphTag   = Identity;
		Exit.OutcomeTag = Outcome;
	}
	static void WireDeactivated(UQuest* From, const FName UtilityKey) { From->NextNodesOnDeactivation.Add(UtilityKey); }

	/** Wires a Quest's Deactivated output, on the Quest node or on the Start node inside it, to another node's Activate or Deactivate input. */
	static void WireDeactivated(UQuest* From, const FGameplayTag To)             { From->NextNodesOnDeactivation.Add(To.GetTagName()); }
	static void WireDeactivatedToDeactivate(UQuest* From, const FGameplayTag To) { From->NextNodesToDeactivateOnDeactivation.Add(To.GetTagName()); }
	static void SetInnerGraphs(UQuestStepGateTestDeactivateQuest* Node, const bool bInnerGraphs) { Node->bDeactivateInnerGraphs = bInnerGraphs; }

	/** What an Add Fact node adds, and what a Grant Rewards node grants. */
	static void AddFact(UQuestStepGateTestAddFact* Node, const FGameplayTag Fact)              { Node->Facts.AddTag(Fact); }
	static void AddReward(UQuestStepGateTestRewardNode* Node, UQuestRewardBase* Reward)        { Node->Rewards.Add(Reward); }

	/**
	 * Lists a Grant Rewards node under one of a node's outcomes, or under NAME_None for any outcome, as the compiler does for each one
	 * that a wire from there reaches.
	 */
	template <typename TNode>
	static void AdvertiseReward(TNode* From, const FName PathIdentity, const FName RewardNodeKey)
	{
		From->ReachableRewardsByPath.FindOrAdd(PathIdentity).RewardNodeKeys.Add(RewardNodeKey);
	}

	/** What a node's outcomes pay in this manager's game, each with the any-outcome rewards added. */
	static TMap<FGameplayTag, FQuestRewardPreviewList> AdvertisedWithAnyOutcome(const UQuestManagerSubsystem* M, const FGameplayTag Tag)
	{
		return M->ResolveAllAdvertisedRewardsByOutcome(Tag, nullptr);
	}

	/** Everything the manager keeps outside world state and quest history, one line each, for a test that compares two games. */
	static TArray<FString> DescribeManager(const UQuestManagerSubsystem* M)
	{
		TArray<FString> Lines;
		for (const FGameplayTag& Tag : M->UnfinishedRuns) { Lines.Add(TEXT("unfinished ") + Tag.ToString()); }
		for (const auto& Each : M->DeferredCompletions) { Lines.Add(TEXT("completion waiting ") + Each.Key.ToString() + TEXT(" ") + Each.Value.OutcomeTag.ToString()); }
		for (const auto& Each : M->StoredOutcomes) { Lines.Add(TEXT("outcome stored ") + Each.Key.ToString() + TEXT(" ") + Each.Value.OutcomeTag.ToString()); }
		for (const auto& Each : M->EnablementWatches)
		{
			Lines.Add(FString::Printf(TEXT("watching %s met=%d enabled=%d"), *Each.Key.ToString(), Each.Value.bLastKnownSatisfied, Each.Value.bLastKnownEnabled));
		}
		for (const auto& Each : M->LoadedNodeInstances)
		{
			if (M->IsAwaitingPrerequisite(Each.Value)) { Lines.Add(TEXT("armed ") + Each.Key.ToString()); }
		}
		Lines.Add(FString::Printf(TEXT("%d parked, %d holds"), M->ParkedActivations.Num(), M->ActiveHolds.Num()));
		return Lines;
	}

	/** Wires a Step's Any Outcome output to an exit of the questline, so the questline completes with this outcome whatever the Step's was. */
	static void WireAnyOutcomeToQuestlineExit(UQuestStep* From, const FGameplayTag Outcome, const FGameplayTag Identity)
	{
		FQuestGraphResolution& Exit = From->ResolvedGraphsOnAnyOutcome.AddDefaulted_GetRef();
		Exit.GraphTag   = Identity;
		Exit.OutcomeTag = Outcome;
	}

	/** Puts a utility node inside a Quest or the questline, under the kind of key the compiler gives one, and returns that key. */
	static FName AddUtility(UQuestlineGraph* Graph, const FGameplayTag QuestTag, UQuestNodeBase* Utility)
	{
		const FString Path = QuestTag.ToString().RightChop(FQuestTagComposer::IdentityNamespace.Len());
		const FName Key(*FString::Printf(TEXT("Util_%s__%s"), *Utility->GetName(), *Path));
		Graph->CompiledNodes.Add(Key, Utility);
		return Key;
	}

	/** Puts a node in the Activation Group with this tag. */
	template <typename TNode>
	static void SetGroup(TNode* Node, const FGameplayTag GroupTag) { Node->GroupTag = GroupTag; }

	/** What Set Blocked and Clear Blocked nodes act on, and whether they reach inside it. */
	template <typename TNode>
	static void AddTarget(TNode* Node, const FGameplayTag QuestTag) { Node->TargetQuestTags.AddTag(QuestTag); }
	static void SetInnerGraphs(UQuestStepGateTestSetBlocked* Node, const bool bInnerGraphs)   { Node->bBlockInnerGraphs = bInnerGraphs; }
	static void SetInnerGraphs(UQuestStepGateTestClearBlocked* Node, const bool bInnerGraphs) { Node->bUnblockInnerGraphs = bInnerGraphs; }

	/** The ID a save finds this node by when it was still waiting. The same in the game that saves and in the one that loads. */
	template <typename TNode>
	static void SetSaveId(TNode* Node, const FGuid& Id) { Node->QuestContentGuid = Id; }

	/** Has the questline grant this reward when it completes with this outcome. */
	static void AddQuestlineReward(UQuestlineGraph* Graph, const FGameplayTag Outcome, UQuestRewardBase* Reward)
	{
		Graph->CompiledQuestlineRewards.FindOrAdd(Graph->CompiledIdentityTag).RewardsByOutcome.FindOrAdd(Outcome).Rewards.Add(Reward);
	}

	/** Wires a utility node's Forward output to another node, or to the exit of the Quest it is in. */
	template <typename TNode>
	static void WireForward(TNode* From, const FGameplayTag To)  { From->NextNodesOnForward.Add(To.GetTagName()); }
	template <typename TNode>
	static void WireForward(TNode* From, const FName UtilityKey) { From->NextNodesOnForward.Add(UtilityKey); }
	static void WireForwardExit(UQuestStepGateTestUtility* From, const FGameplayTag Outcome, const FGameplayTag QuestTag)
	{
		FQuestBoundaryCompletion& Exit = From->BoundaryCompletionsOnForward.AddDefaulted_GetRef();
		Exit.WrapperTagName = QuestTag.GetTagName();
		Exit.OutcomeTag     = Outcome;
	}

	/** Puts a Step inside a Quest. A Step in a nested Quest goes in every Quest around it, the nearest first. */
	static void PutInside(UQuestStep* Step, const FGameplayTag StepTag, UQuest* Quest, const FGameplayTag QuestTag)
	{
		Quest->InnerStepTags.Add(StepTag);
		Step->AncestorContainerTags.Add(QuestTag);
	}

	/** Has a Quest, or the questline itself, start this node when it starts. */
	static void AddEntry(UQuest* Quest, const FGameplayTag NodeTag)          { Quest->EntryStepTags.Add(NodeTag.GetTagName()); }
	static void AddEntry(UQuestlineGraph* Graph, const FGameplayTag NodeTag) { Graph->EntryNodeTags.Add(NodeTag.GetTagName()); }
	static void AddEntry(UQuest* Quest, const FName UtilityKey)              { Quest->EntryStepTags.Add(UtilityKey); }
	static void AddEntry(UQuestlineGraph* Graph, const FName UtilityKey)     { Graph->EntryNodeTags.Add(UtilityKey); }

	/** Has a Quest start this node when one outcome of one quest leads to it, as a wire from its Entry node's output for that does. */
	static void AddEntryFrom(UQuest* Quest, const FGameplayTag Source, const FGameplayTag Outcome, const FGameplayTag NodeTag)
	{
		FQuestEntryDestination& Entry = Quest->EntryStepTagsByPath.FindOrAdd(Outcome.GetTagName()).Destinations.AddDefaulted_GetRef();
		Entry.DestTag = NodeTag.GetTagName();
		Entry.SourceFilter = Source.GetTagName();
	}

	/** Makes a Quest a Linked Questline that places the questline with this identity. */
	static void MakeLinkedQuestline(UQuest* Quest, const FGameplayTag Identity)
	{
		Quest->bIsLinkedQuestlinePlacement = true;
		Quest->LinkedInnerIdentityTag = Identity;
	}

	/** Gives a node a second tag that it shares with every other copy of the same Step, as the compiler does for what a Linked Questline places. */
	static void ShareTag(UQuestlineGraph* Graph, const FGameplayTag NodeTag, const FGameplayTag Shared)
	{
		FQuestCompiledNodeAlias& Alias = Graph->CompiledNodeAliases.AddDefaulted_GetRef();
		Alias.ContextualFName = NodeTag.GetTagName();
		Alias.AliasFName      = Shared.GetTagName();
	}

	/** Turns Resettable Replay on for the questline itself. SetResettable does it for what is inside. */
	static void SetQuestlineResettable(UQuestlineGraph* Graph)
	{
		Graph->ResettableReplay = EResettableReplay::Enabled;
		Graph->bCompiledResettableReplay = true;
	}

	/** Starts the questline as Start Questline does, which registers it first. */
	static void StartQuestline(UQuestManagerSubsystem* M, UQuestlineGraph* Graph) { M->ActivateQuestlineGraph(Graph); }
	static void StartQuestline(UQuestManagerSubsystem* M, UQuestlineGraph* Graph, const FQuestObjectiveActivationParams& With)
	{
		M->ActivateQuestlineGraph(Graph, With);
	}

	/** Has a utility node pass its activation on in this manager's game. Only a manager makes the call a node is handed. */
	static void Open(UQuestManagerSubsystem* M, UQuestStepGateTestUtility* Node) { Node->Open(M->MakeNodeCall()); }

	/** Ends the questline's run as End Questline Run does. */
	static void EndQuestlineRun(UQuestManagerSubsystem* M, UQuestlineGraph* Graph) { M->EndQuestlineRun(Graph); }

	/** Goes back to a new game as Reset Quest State does. */
	static void StartANewGame(UQuestManagerSubsystem* M) { M->ResetQuestState(); }

	static void SetObjectiveClass(UQuestStep* Step, UClass* Class)              { Step->QuestObjective = TSoftClassPtr<UQuestObjective>(Class); }
	static void SetObjectiveClassPath(UQuestStep* Step, const TCHAR* Path)      { Step->QuestObjective = TSoftClassPtr<UQuestObjective>(FSoftObjectPath(Path)); }
	static void SetNumberOfElements(UQuestStep* Step, const int32 Count)        { Step->NumberOfElements = Count; }

	/** What Resettable Replay compiles to on a Quest or a Step. */
	template <typename TNode>
	static void SetResettable(TNode* Node, const bool bResettable)              { Node->bResettableReplay = bResettable; }
	static void SetGateMode(UQuestStep* Step, const EPrerequisiteGateMode Mode) { Step->PrerequisiteGateMode = Mode; }
	template <typename TNode>
	static FPrerequisiteExpression& Prerequisites(TNode* Node)                  { return Node->PrerequisiteExpression; }

	static void Register(UQuestManagerSubsystem* M, UQuestlineGraph* Graph)              { M->RegisterQuestlineGraph(Graph); }
	static void Restore(UQuestManagerSubsystem* M, UQuestlineGraph* Graph)               { M->RestoreQuestlineGraph(Graph); }

	/** Fills the quest catalog from a questline's compiled data without registering it, as a game that only shows quests does. */
	static void Describe(const UQuestManagerSubsystem* M, const UQuestlineGraph* Graph)  { M->DescribeQuestlineGraph(Graph); }
	static int32 RegisteredNodeCount(const UQuestManagerSubsystem* M)                    { return M->LoadedNodeInstances.Num(); }
	/** The compiled questlines that no other questline places, as the manager reads them from the asset registry. */
	static TArray<FAssetData> RootQuestlineAssets(const UQuestManagerSubsystem* M)       { return M->GetRootQuestlineAssets(); }

	/** The name and description a quest or a questline shows, and where a quest sits in the authored order. */
	template <typename TNode>
	static void SetDisplay(TNode* Node, const FText& Name, const FText& Description)     { Node->DisplayName = Name; Node->Description = Description; }
	template <typename TNode>
	static void SetOrder(TNode* Node, const int32 Bias, const int32 Position, const int32 SubtreeEnd)
	{
		Node->NodeInfo.OrderBias = Bias;
		Node->NodeInfo.AuthoredPosition = Position;
		Node->NodeInfo.AuthoredSubtreeEnd = SubtreeEnd;
	}
	static FQuestAdvancementHold Hold(UQuestManagerSubsystem* M, const FGameplayTag Tag) { return M->HoldQuestAdvancement(Tag, TEXT("StepGateTest")); }
	static void Release(UQuestManagerSubsystem* M, const FQuestAdvancementHold& Hold)    { M->ReleaseQuestAdvancement(Hold); }
	static bool IsHeld(const UQuestManagerSubsystem* M, const FGameplayTag Tag)          { return M->IsQuestAdvancementHeld(Tag); }
	static int32 QuestlinesToRestore(const UQuestManagerSubsystem* M)                    { return M->PendingRestoreGraphs.Num(); }
	static bool IsHoldingCompletion(const UQuestManagerSubsystem* M, const FGameplayTag Tag) { return M->DeferredCompletions.Contains(Tag); }
	static bool HasUnfinishedRun(const UQuestManagerSubsystem* M, const FGameplayTag Tag)    { return M->HasUnfinishedRun(Tag); }
	static bool IsWatchingPrerequisites(const UQuestManagerSubsystem* M, const FGameplayTag Tag) { return M->EnablementWatches.Contains(Tag); }

	/** Whether this game is waiting for the node's prerequisite before it starts the node. */
	static bool IsWaiting(const UQuestManagerSubsystem* M, const UQuestNodeBase* Node) { return M->IsAwaitingPrerequisite(Node); }

	/** Whether this manager's game offered the node through a giver, as its record of the node says. */
	static bool WasOffered(const UQuestManagerSubsystem* M, const UQuestNodeBase* Node) { return M->ReadRecord(*Node).bWasGiverGated; }

	/** The manager's counter when the node's latest run started, as its record of the node says. Zero if it has never started. */
	static int32 StartedAt(const UQuestManagerSubsystem* M, const UQuestNodeBase* Node) { return M->ReadRecord(*Node).StartedAt; }

	/** The objective this manager's game holds for the Step, as its record of the Step says. Null when it holds none. */
	static UQuestObjective* LiveObjective(const UQuestManagerSubsystem* M, const UQuestStep* Step) { return M->ReadRecord(*Step).Objective; }

	/** What the Step was last started with in this manager's game, as its record of the Step says. */
	static const FQuestObjectiveRuntimeContext& Received(const UQuestManagerSubsystem* M, const UQuestStep* Step)
	{
		return M->ReadRecord(*Step).Received;
	}

	/** What the node was last activated with and has not started on yet, as this manager's record of the node says. */
	static const FQuestObjectiveRuntimeContext& Pending(const UQuestManagerSubsystem* M, const UQuestNodeBase* Node)
	{
		return M->ReadRecord(*Node).Pending;
	}

	/** What the node waits with in this manager's game, as its record of the node says. Empty once the node has started or ended. */
	static const FQuestObjectiveRuntimeContext& WaitingWith(const UQuestManagerSubsystem* M, const UQuestNodeBase* Node)
	{
		return M->ReadRecord(*Node).Pending;
	}

	/** The moment the node is acting since in this manager's game, as its record says. INDEX_NONE unless the manager is calling it. */
	static int32 ActingSince(const UQuestManagerSubsystem* M, const UQuestNodeBase* Node) { return M->ReadRecord(*Node).ActingSince; }

	// Every game in a process shares one copy of each compiled node, so the manager holds the nodes it registered as const and so does
	// each thing it has queued to do. These stop compiling if either goes back to a pointer that a game could write through.
	static_assert(std::is_const_v<decltype(UQuestManagerSubsystem::LoadedNodeInstances)::ValueType::ElementType>,
		"the quest manager holds its registered nodes as const");
	static_assert(std::is_const_v<decltype(FQuestToDo::Node)::ElementType>, "a queued piece of the manager's work holds its node as const");

	/** Gives a Prerequisite Rule the fact it keeps, and hands back what it checks for the test to fill in. */
	static FPrerequisiteExpression& MakeRule(UQuestPrereqRuleNode* Rule, const FGameplayTag Fact) { Rule->GroupTag = Fact; return Rule->Expression; }

	/** The ID a node was authored with. The event that a completion of the node starts is known by it, and has no identity without it. */
	template <typename TNode>
	static void SetAuthoredId(TNode* Node, const FGuid& Id) { Node->AuthoredNodeGuid = Id; }

	/** Has the manager listen a second time for a rule or a group listener, as registering it twice would. */
	static void ListenAgain(UQuestManagerSubsystem* M, UQuestPrereqRuleNode* Rule) { M->ListenForRule(Rule, Rule->Expression); }
	static void ListenAgain(UQuestManagerSubsystem* M, UQuestStepGateTestGroupListener* Listener)
	{
		M->ListenForActivationGroup(Listener, Listener->GroupTag);
	}

	/** What TryFireAllDeferredCompletions does for each Step in its snapshot, asked for one Step directly. */
	static void TryFireHeldCompletion(UQuestManagerSubsystem* M, const FGameplayTag Tag) { M->TryFireDeferredCompletion(Tag); }
};

namespace QuestStepGateTest
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/**
	 * Fixture tags, registered per test and gone when it ends (see FScopedFixtureGameplayTags). Gated and Source are two
	 * Steps of one questline. Each needs every State fact and its path fact registered, because the manager writes them as
	 * the Step runs: an unregistered State fact is dropped silently, and an unregistered path fact only logs a Warning, which
	 * doesn't fail the test. The questline needs its State facts too, since it is Live while any Step in it is active. DoorOpen is
	 * the fact a prerequisite reads; it sits outside the SimpleQuest namespace, like a game's own.
	 */
	FGameplayTag TAG_StepGate_Questline;
	FGameplayTag TAG_StepGate_Gated;
	FGameplayTag TAG_StepGate_Source;
	FGameplayTag TAG_StepGate_DoorOpen;
	FGameplayTag TAG_StepGate_Done;
	FGameplayTag TAG_StepGate_Other;
	FGameplayTag TAG_StepGate_QuestlineFacts[7];
	FGameplayTag TAG_StepGate_GatedFacts[8];
	FGameplayTag TAG_StepGate_SourceFacts[8];

	const EQuestStateLeaf StepGateStateLeaves[] = { EQuestStateLeaf::Live, EQuestStateLeaf::Started, EQuestStateLeaf::Completed,
		EQuestStateLeaf::PendingGiver, EQuestStateLeaf::Deactivated, EQuestStateLeaf::Blocked, EQuestStateLeaf::Held };

	struct FStepGateTags : FScopedFixtureGameplayTags
	{
		FStepGateTags() : FScopedFixtureGameplayTags(UE_PLUGIN_NAME, UE_MODULE_NAME, {
			{ TAG_StepGate_Questline,      TEXT("SimpleQuest.Questline.StepGateFixture") },
			{ TAG_StepGate_Gated,          TEXT("SimpleQuest.Questline.StepGateFixture.Gated") },
			{ TAG_StepGate_Source,         TEXT("SimpleQuest.Questline.StepGateFixture.Source") },
			{ TAG_StepGate_DoorOpen,       TEXT("StepGateFixture.DoorOpen") },
			{ TAG_StepGate_Done,           TEXT("SimpleQuest.Outcome.StepGateFixture.Done") },
			{ TAG_StepGate_Other,          TEXT("SimpleQuest.Outcome.StepGateFixture.Other") },
			{ TAG_StepGate_QuestlineFacts[0], TEXT("SimpleQuest.State.StepGateFixture.Live") },
			{ TAG_StepGate_QuestlineFacts[1], TEXT("SimpleQuest.State.StepGateFixture.Started") },
			{ TAG_StepGate_QuestlineFacts[2], TEXT("SimpleQuest.State.StepGateFixture.Completed") },
			{ TAG_StepGate_QuestlineFacts[3], TEXT("SimpleQuest.State.StepGateFixture.PendingGiver") },
			{ TAG_StepGate_QuestlineFacts[4], TEXT("SimpleQuest.State.StepGateFixture.Deactivated") },
			{ TAG_StepGate_QuestlineFacts[5], TEXT("SimpleQuest.State.StepGateFixture.Blocked") },
			{ TAG_StepGate_QuestlineFacts[6], TEXT("SimpleQuest.State.StepGateFixture.Held") },
			{ TAG_StepGate_GatedFacts[0],  TEXT("SimpleQuest.State.StepGateFixture.Gated.Live") },
			{ TAG_StepGate_GatedFacts[1],  TEXT("SimpleQuest.State.StepGateFixture.Gated.Started") },
			{ TAG_StepGate_GatedFacts[2],  TEXT("SimpleQuest.State.StepGateFixture.Gated.Completed") },
			{ TAG_StepGate_GatedFacts[3],  TEXT("SimpleQuest.State.StepGateFixture.Gated.PendingGiver") },
			{ TAG_StepGate_GatedFacts[4],  TEXT("SimpleQuest.State.StepGateFixture.Gated.Deactivated") },
			{ TAG_StepGate_GatedFacts[5],  TEXT("SimpleQuest.State.StepGateFixture.Gated.Blocked") },
			{ TAG_StepGate_GatedFacts[6],  TEXT("SimpleQuest.State.StepGateFixture.Gated.Held") },
			{ TAG_StepGate_GatedFacts[7],  TEXT("SimpleQuest.State.StepGateFixture.Gated.Path.StepGateFixture.Done") },
			{ TAG_StepGate_SourceFacts[0], TEXT("SimpleQuest.State.StepGateFixture.Source.Live") },
			{ TAG_StepGate_SourceFacts[1], TEXT("SimpleQuest.State.StepGateFixture.Source.Started") },
			{ TAG_StepGate_SourceFacts[2], TEXT("SimpleQuest.State.StepGateFixture.Source.Completed") },
			{ TAG_StepGate_SourceFacts[3], TEXT("SimpleQuest.State.StepGateFixture.Source.PendingGiver") },
			{ TAG_StepGate_SourceFacts[4], TEXT("SimpleQuest.State.StepGateFixture.Source.Deactivated") },
			{ TAG_StepGate_SourceFacts[5], TEXT("SimpleQuest.State.StepGateFixture.Source.Blocked") },
			{ TAG_StepGate_SourceFacts[6], TEXT("SimpleQuest.State.StepGateFixture.Source.Held") },
			{ TAG_StepGate_SourceFacts[7], TEXT("SimpleQuest.State.StepGateFixture.Source.Path.StepGateFixture.Done") } })
		{
		}
	};

	/**
	 * Tags for a Quest inside the questline: Chapter, which holds the Step Inner and the Quest Nested, which holds the Step Deep. Linked
	 * is the questline that Chapter places, for the test where Chapter is a Linked Questline. Only FChapterFixture registers them.
	 */
	FGameplayTag TAG_StepGate_Chapter;
	FGameplayTag TAG_StepGate_Inner;
	FGameplayTag TAG_StepGate_Nested;
	FGameplayTag TAG_StepGate_Deep;
	FGameplayTag TAG_StepGate_Linked;
	FGameplayTag TAG_StepGate_ChapterFacts[35];

	struct FChapterTags : FScopedFixtureGameplayTags
	{
		FChapterTags() : FScopedFixtureGameplayTags(UE_PLUGIN_NAME, UE_MODULE_NAME, {
			{ TAG_StepGate_Chapter, TEXT("SimpleQuest.Questline.StepGateFixture.Chapter") },
			{ TAG_StepGate_Inner,   TEXT("SimpleQuest.Questline.StepGateFixture.Chapter.Inner") },
			{ TAG_StepGate_Nested,  TEXT("SimpleQuest.Questline.StepGateFixture.Chapter.Nested") },
			{ TAG_StepGate_Deep,    TEXT("SimpleQuest.Questline.StepGateFixture.Chapter.Nested.Deep") },
			{ TAG_StepGate_Linked,  TEXT("SimpleQuest.Questline.StepGateLinked") },
			{ TAG_StepGate_ChapterFacts[0],  TEXT("SimpleQuest.State.StepGateFixture.Chapter.Live") },
			{ TAG_StepGate_ChapterFacts[1],  TEXT("SimpleQuest.State.StepGateFixture.Chapter.Started") },
			{ TAG_StepGate_ChapterFacts[2],  TEXT("SimpleQuest.State.StepGateFixture.Chapter.Completed") },
			{ TAG_StepGate_ChapterFacts[3],  TEXT("SimpleQuest.State.StepGateFixture.Chapter.PendingGiver") },
			{ TAG_StepGate_ChapterFacts[4],  TEXT("SimpleQuest.State.StepGateFixture.Chapter.Deactivated") },
			{ TAG_StepGate_ChapterFacts[5],  TEXT("SimpleQuest.State.StepGateFixture.Chapter.Blocked") },
			{ TAG_StepGate_ChapterFacts[6],  TEXT("SimpleQuest.State.StepGateFixture.Chapter.Held") },
			{ TAG_StepGate_ChapterFacts[7],  TEXT("SimpleQuest.State.StepGateFixture.Chapter.Inner.Live") },
			{ TAG_StepGate_ChapterFacts[8],  TEXT("SimpleQuest.State.StepGateFixture.Chapter.Inner.Started") },
			{ TAG_StepGate_ChapterFacts[9],  TEXT("SimpleQuest.State.StepGateFixture.Chapter.Inner.Completed") },
			{ TAG_StepGate_ChapterFacts[10], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Inner.PendingGiver") },
			{ TAG_StepGate_ChapterFacts[11], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Inner.Deactivated") },
			{ TAG_StepGate_ChapterFacts[12], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Inner.Blocked") },
			{ TAG_StepGate_ChapterFacts[13], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Inner.Held") },
			{ TAG_StepGate_ChapterFacts[14], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Live") },
			{ TAG_StepGate_ChapterFacts[15], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Started") },
			{ TAG_StepGate_ChapterFacts[16], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Completed") },
			{ TAG_StepGate_ChapterFacts[17], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.PendingGiver") },
			{ TAG_StepGate_ChapterFacts[18], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Deactivated") },
			{ TAG_StepGate_ChapterFacts[19], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Blocked") },
			{ TAG_StepGate_ChapterFacts[20], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Held") },
			{ TAG_StepGate_ChapterFacts[21], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Deep.Live") },
			{ TAG_StepGate_ChapterFacts[22], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Deep.Started") },
			{ TAG_StepGate_ChapterFacts[23], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Deep.Completed") },
			{ TAG_StepGate_ChapterFacts[24], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Deep.PendingGiver") },
			{ TAG_StepGate_ChapterFacts[25], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Deep.Deactivated") },
			{ TAG_StepGate_ChapterFacts[26], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Deep.Blocked") },
			{ TAG_StepGate_ChapterFacts[27], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Deep.Held") },
			{ TAG_StepGate_ChapterFacts[28], TEXT("SimpleQuest.State.StepGateLinked.Live") },
			{ TAG_StepGate_ChapterFacts[29], TEXT("SimpleQuest.State.StepGateLinked.Started") },
			{ TAG_StepGate_ChapterFacts[30], TEXT("SimpleQuest.State.StepGateLinked.Completed") },
			{ TAG_StepGate_ChapterFacts[31], TEXT("SimpleQuest.State.StepGateLinked.PendingGiver") },
			{ TAG_StepGate_ChapterFacts[32], TEXT("SimpleQuest.State.StepGateLinked.Deactivated") },
			{ TAG_StepGate_ChapterFacts[33], TEXT("SimpleQuest.State.StepGateLinked.Blocked") },
			{ TAG_StepGate_ChapterFacts[34], TEXT("SimpleQuest.State.StepGateLinked.Held") } })
		{
		}
	};

	/**
	 * A game instance and its world, with nothing in the world to draw, simulate, or play. The engine's own FTestWorldWrapper makes a full
	 * one, which takes graphics memory in an editor that has a window. That is only freed between frames, and a test runs inside one frame,
	 * so a test that makes hundreds of worlds would run out.
	 */
	class FBareTestWorld
	{
	public:
		FBareTestWorld() = default;
		UE_NONCOPYABLE(FBareTestWorld);
		~FBareTestWorld()
		{
			if (!World || !UObjectInitialized() || IsEngineExitRequested()) return;
			World->RemoveFromRoot();
			World->GetGameInstance()->Shutdown();
			GEngine->DestroyWorldContext(World);
			World->DestroyWorld(false);
		}

		void Create()
		{
			UGameInstance* GameInstance = NewObject<UGameInstance>(GEngine);
			const UWorld::InitializationValues Bare = UWorld::InitializationValues().InitializeScenes(false).CreatePhysicsScene(false).CreateFXSystem(false)
				.AllowAudioPlayback(false).CreateNavigation(false).CreateAISystem(false).ShouldSimulatePhysics(false).RequiresHitProxies(false);
			World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None, nullptr, true, ERHIFeatureLevel::Num, &Bare);
			World->SetShouldTick(false);

			FWorldContext& Context = GEngine->CreateNewWorldContext(EWorldType::Game);
			Context.OwningGameInstance = GameInstance;
			World->SetGameInstance(GameInstance);
			Context.SetCurrentWorld(World);
			GameInstance->Init();
		}

		UWorld* GetTestWorld() const { return World; }

	private:
		UWorld* World = nullptr;   // in the root set until the destructor
	};

	/**
	 * A real game instance and world, so every subsystem lookup - the bus, world state, quest state - resolves the way it
	 * does in a game, and a fact or a request published here reaches the manager the way it would there.
	 * The questline holds two Steps built in code: Gated, whose prerequisites and gate setting each test sets, and Source,
	 * which Gated can depend on. Both run UQuestStepGateTestObjective.
	 *
	 * Known limit: the test world is never ticked, so nothing scheduled for a later frame runs. World timers never fire, and a
	 * completed objective stays with its Step, where in a game it is released at the end of the frame. Members are destroyed in
	 * reverse order: the world and its subsystems first, the fixture tags last.
	 */
	struct FFixture
	{
		FStepGateTags Tags;
		TStrongObjectPtr<UQuestlineGraph> Graph;
		TStrongObjectPtr<UQuestStepGateTestListener> Listener;
		FBareTestWorld World;

		UQuestManagerSubsystem* Manager = nullptr;
		UWorldStateSubsystem* WorldState = nullptr;
		UQuestStateSubsystem* QuestState = nullptr;
		USignalSubsystem* Signals = nullptr;
		UQuestStep* Gated = nullptr;
		UQuestStep* Source = nullptr;

		/** Brings up the game instance, checks the fixture tags resolve, and builds the two Steps. Register() comes later. */
		bool Build(FAutomationTestBase& Test)
		{
			World.Create();
			UGameInstance* GameInstance = World.GetTestWorld()->GetGameInstance();
			if (!Test.TestNotNull(TEXT("the test world's game instance"), GameInstance)) return false;
			Manager    = GameInstance->GetSubsystem<UQuestManagerSubsystem>();
			WorldState = GameInstance->GetSubsystem<UWorldStateSubsystem>();
			QuestState = GameInstance->GetSubsystem<UQuestStateSubsystem>();
			Signals    = GameInstance->GetSubsystem<USignalSubsystem>();
			if (!Test.TestNotNull(TEXT("the test world's quest manager"), Manager)
				|| !Test.TestNotNull(TEXT("the test world's world state"), WorldState)
				|| !Test.TestNotNull(TEXT("the test world's quest state"), QuestState)
				|| !Test.TestNotNull(TEXT("the test world's signal bus"), Signals))
			{
				return false;
			}
			UE_LOG(LogSimpleQuestActivation, Log, TEXT("StepGate fixture: game instance '%s', quest manager '%s'"),
				*GameInstance->GetName(), *Manager->GetClass()->GetName());

			// Detector check: every fact the run writes must resolve, or a write is dropped and a test can pass on nothing.
			for (const FGameplayTag Tag : { TAG_StepGate_Questline, TAG_StepGate_Gated, TAG_StepGate_Source })
			{
				if (!HasEveryStateFact(Test, Tag)) return false;
			}
			for (const FGameplayTag StepTag : { TAG_StepGate_Gated, TAG_StepGate_Source })
			{
				if (!FQuestTagComposer::ResolvePathFactTag(StepTag, TAG_StepGate_Done.GetTagName()).IsValid())
				{
					Test.AddError(FString::Printf(TEXT("fixture: '%s' has no registered path fact for '%s'; the tag names in FStepGateTags ")
						TEXT("no longer match FQuestTagComposer::MakeNodePathFact"), *StepTag.ToString(), *TAG_StepGate_Done.ToString()));
					return false;
				}
			}

			Graph.Reset(NewObject<UQuestlineGraph>(GetTransientPackage()));
			FQuestStepGateTestAccess::SetIdentity(Graph.Get(), TAG_StepGate_Questline);
			Gated  = AddStep(TAG_StepGate_Gated);
			Source = AddStep(TAG_StepGate_Source);

			Listener.Reset(NewObject<UQuestStepGateTestListener>());
			Signals->SubscribeMessage<FQuestProgressRefusedEvent>(TAG_StepGate_Gated, Listener.Get(), &UQuestStepGateTestListener::OnProgressRefused);
			Signals->SubscribeMessage<FQuestUnblockedEvent>(TAG_StepGate_Gated, Listener.Get(), &UQuestStepGateTestListener::OnUnblocked);
			Signals->SubscribeMessage<FQuestEndedEvent>(TAG_StepGate_Gated, Listener.Get(), &UQuestStepGateTestListener::OnEnded);
			return true;
		}

		/** False, with an error, unless every State fact the manager writes for this tag is registered. */
		bool HasEveryStateFact(FAutomationTestBase& Test, const FGameplayTag Tag) const
		{
			for (const EQuestStateLeaf Leaf : StepGateStateLeaves)
			{
				if (!FQuestTagComposer::ResolveStateFactTag(Tag, Leaf).IsValid())
				{
					Test.AddError(FString::Printf(TEXT("fixture: '%s' has no registered State fact for leaf %d; the fixture's tag names no ")
						TEXT("longer match FQuestTagComposer::MakeStateFact"), *Tag.ToString(), static_cast<int32>(Leaf)));
					return false;
				}
			}
			return true;
		}

		UQuestStep* AddStep(const FGameplayTag StepTag)
		{
			UQuestStep* Step = NewObject<UQuestStep>(Graph.Get());
			FQuestStepGateTestAccess::SetObjectiveClass(Step, UQuestStepGateTestObjective::StaticClass());
			FQuestStepGateTestAccess::AddNode(Graph.Get(), StepTag, Step);
			return Step;
		}

		/** Puts a utility node inside a Quest, or in the questline itself, and hands back the key that wires to it need. */
		template <typename TNode>
		FName AddUtility(const FGameplayTag QuestTag, TNode*& OutNode)
		{
			OutNode = NewObject<TNode>(Graph.Get());
			return FQuestStepGateTestAccess::AddUtility(Graph.Get(), QuestTag, OutNode);
		}

		/** Registers the questline as a loaded one is registered. Set prerequisites and gate settings before this. */
		void Register() { FQuestStepGateTestAccess::Register(Manager, Graph.Get()); }

		/** Brings the questline back as a save load does, in place of Register(). Put the saved facts in world state first. */
		void Restore() { FQuestStepGateTestAccess::Restore(Manager, Graph.Get()); }

		/** A questline asset has the same path in every game. This one is made anew for each, so the save has to be told where it is now. */
		void NameItsQuestline(FSimpleQuestSaveSnapshot& Save) const
		{
			const FSoftObjectPath Path(Graph.Get());
			for (TArray<FSoftObjectPath>* Paths : { &Save.ActiveGraphs, &Save.ToDo.Graphs }) { if (!Paths->IsEmpty()) { *Paths = { Path }; } }
			for (FQuestToDo& Item : Save.ToDo.Items) { if (!Item.Graph.IsNull()) { Item.Graph = Graph.Get(); } }
		}

		/** Also records what happens to Gated from its offer to its start. Not in Build, which would change the other tests' sequences. */
		void ListenToTheOffer()
		{
			UQuestStepGateTestListener* Hears = Listener.Get();
			Signals->SubscribeMessage<FQuestActivatedEvent>(TAG_StepGate_Gated, Hears, &UQuestStepGateTestListener::OnActivated);
			Signals->SubscribeMessage<FQuestActivationFailedEvent>(TAG_StepGate_Gated, Hears, &UQuestStepGateTestListener::OnActivationFailed);
			Signals->SubscribeMessage<FQuestEnabledEvent>(TAG_StepGate_Gated, Hears, &UQuestStepGateTestListener::OnEnabled);
			Signals->SubscribeMessage<FQuestDisabledEvent>(TAG_StepGate_Gated, Hears, &UQuestStepGateTestListener::OnDisabled);
			Signals->SubscribeMessage<FQuestGiveBlockedEvent>(TAG_StepGate_Gated, Hears, &UQuestStepGateTestListener::OnGiveBlocked);
			Signals->SubscribeMessage<FQuestStartedEvent>(TAG_StepGate_Gated, Hears, &UQuestStepGateTestListener::OnStarted);
			Signals->SubscribeMessage<FQuestBlockedEvent>(TAG_StepGate_Gated, Hears, &UQuestStepGateTestListener::OnBlocked);
		}

		/** Also records Gated's prerequisites being met or no longer met. A test that wants it asks, for the same reason. */
		void ListenToPrerequisites()
		{
			Signals->SubscribeMessage<FQuestPrereqStatusFlippedEvent>(TAG_StepGate_Gated, Listener.Get(),
				&UQuestStepGateTestListener::OnPrereqStatusFlipped);
		}

		/** Also records Gated's progress, and which Trigger component each PROGRESS credits. A test that wants it asks. */
		void ListenToProgress()
		{
			Signals->SubscribeMessage<FQuestProgressEvent>(TAG_StepGate_Gated, Listener.Get(), &UQuestStepGateTestListener::OnProgress);
		}

		/**
		 * Also records DEACTIVATED and COMPLETED for each of these, by name. Each tag is listened to alone, so a Quest's entries never
		 * include what happens to something inside it.
		 */
		void ListenByName(const TArray<FGameplayTag>& QuestTags)
		{
			for (const FGameplayTag& QuestTag : QuestTags)
			{
				Signals->SubscribeMessage<FQuestDeactivatedEvent>(QuestTag, Listener.Get(), &UQuestStepGateTestListener::OnNamedDeactivated,
					FSignalRoutingDefaults::ExactOnly);
				Signals->SubscribeMessage<FQuestEndedEvent>(QuestTag, Listener.Get(), &UQuestStepGateTestListener::OnNamedEnded,
					FSignalRoutingDefaults::ExactOnly);
			}
		}

		/** ListenByName, plus ACTIVATED and STARTED, for a test about what comes when. Also counts ENTRY RECORDED for each. */
		void FollowByName(const TArray<FGameplayTag>& QuestTags)
		{
			for (const FGameplayTag& QuestTag : QuestTags)
			{
				Signals->SubscribeMessage<FQuestActivatedEvent>(QuestTag, Listener.Get(), &UQuestStepGateTestListener::OnNamedActivated,
					FSignalRoutingDefaults::ExactOnly);
				Signals->SubscribeMessage<FQuestStartedEvent>(QuestTag, Listener.Get(), &UQuestStepGateTestListener::OnNamedStarted,
					FSignalRoutingDefaults::ExactOnly);
				Signals->SubscribeMessage<FQuestEntryRecordedEvent>(QuestTag, Listener.Get(), &UQuestStepGateTestListener::OnEntryRecorded,
					FSignalRoutingDefaults::ExactOnly);
			}
			ListenByName(QuestTags);
		}

		/** Records BLOCKED, UNBLOCKED, ENABLED, and DISABLED for each of these, by name and each tag alone, as ListenByName does. */
		void ListenToBlocks(const TArray<FGameplayTag>& QuestTags)
		{
			for (const FGameplayTag& QuestTag : QuestTags)
			{
				Signals->SubscribeMessage<FQuestBlockedEvent>(QuestTag, Listener.Get(), &UQuestStepGateTestListener::OnNamedBlocked,
					FSignalRoutingDefaults::ExactOnly);
				Signals->SubscribeMessage<FQuestUnblockedEvent>(QuestTag, Listener.Get(), &UQuestStepGateTestListener::OnNamedUnblocked,
					FSignalRoutingDefaults::ExactOnly);
				Signals->SubscribeMessage<FQuestEnabledEvent>(QuestTag, Listener.Get(), &UQuestStepGateTestListener::OnNamedEnabled,
					FSignalRoutingDefaults::ExactOnly);
				Signals->SubscribeMessage<FQuestDisabledEvent>(QuestTag, Listener.Get(), &UQuestStepGateTestListener::OnNamedDisabled,
					FSignalRoutingDefaults::ExactOnly);
			}
		}

		/** Starts a Step or a Quest the way Activate Quest does - a request on the bus - and checks it went Live. */
		bool StartLive(FAutomationTestBase& Test, const UQuestNodeBase* Node)
		{
			const FGameplayTag NodeTag = Node->GetContextualTag();
			RequestActivation(NodeTag);
			// A precondition, not a claim under test: every later "it didn't complete" would also pass for one that never ran.
			return Test.TestTrue(*FString::Printf(TEXT("'%s' went Live when started"), *NodeTag.ToString()), IsLive(NodeTag));
		}

		/** Starts a Step through a Giver: registers one, starts the Step (it waits for the Giver), gives it, checks it runs. */
		bool StartGiven(FAutomationTestBase& Test, const UQuestStep* Step)
		{
			const FGameplayTag StepTag = Step->GetContextualTag();
			Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(StepTag));
			RequestActivation(StepTag);
			if (!Test.TestTrue(*FString::Printf(TEXT("'%s' waits for its Giver once started"), *StepTag.ToString()),
				FQuestLifecycleQuery::IsPendingGiver(WorldState, StepTag)))
			{
				return false;
			}
			Signals->PublishMessage(Tag_Channel_QuestGiven, FQuestGivenEvent(StepTag));
			return Test.TestTrue(*FString::Printf(TEXT("'%s' went Live when given"), *StepTag.ToString()), IsLive(StepTag))
				&& Test.TestTrue(*FString::Printf(TEXT("'%s' counts as given"), *StepTag.ToString()),
					FQuestStepGateTestAccess::WasOffered(Manager, Step));
		}

		bool IsLive(const FGameplayTag Tag) const         { return FQuestLifecycleQuery::IsLive(WorldState, Tag); }
		bool IsPendingGiver(const FGameplayTag Tag) const { return FQuestLifecycleQuery::IsPendingGiver(WorldState, Tag); }
		bool IsStarted(const FGameplayTag Tag) const      { return FQuestLifecycleQuery::IsStarted(WorldState, Tag); }
		bool IsCompleted(const FGameplayTag Tag) const    { return FQuestLifecycleQuery::IsCompleted(WorldState, Tag); }
		bool IsBlocked(const FGameplayTag Tag) const      { return FQuestLifecycleQuery::IsBlocked(WorldState, Tag); }
		bool IsHolding(const FGameplayTag Tag) const      { return FQuestStepGateTestAccess::IsHoldingCompletion(Manager, Tag); }

		/** Whether this game is waiting for the node's prerequisite before it starts the node. */
		bool IsWaiting(const UQuestNodeBase* Node) const  { return FQuestStepGateTestAccess::IsWaiting(Manager, Node); }

		/** Starts in this quest's history, and how many of them ENTRY RECORDED has announced to a test that uses FollowByName. */
		int32 StartsOf(const FGameplayTag Tag) const          { return QuestState->GetEntryCount(Tag); }
		int32 AnnouncedStartsOf(const FGameplayTag Tag) const { return Listener->EntriesRecorded.FindRef(Tag); }

		/** The phase read a UI or a late subscriber gets: would a give succeed now? */
		bool IsEnabled(const FGameplayTag Tag) const      { return FQuestLifecycleQuery::GetPhase(WorldState, QuestState, Tag).bEnabled; }

		/** Registers a Giver for a Step and starts the Step, which puts it up for that Giver. */
		void Offer(const FGameplayTag Tag)
		{
			Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(Tag));
			RequestActivation(Tag);
		}
		void Give(const FGameplayTag Tag) { Signals->PublishMessage(Tag_Channel_QuestGiven, FQuestGivenEvent(Tag)); }

		/** The objective this game holds for a Step, and what the Step was last started with in this game. Both are on the game's record. */
		UQuestObjective* LiveObjective(const UQuestStep* Step) const { return FQuestStepGateTestAccess::LiveObjective(Manager, Step); }
		const FQuestObjectiveRuntimeContext& Received(const UQuestStep* Step) const
		{
			return FQuestStepGateTestAccess::Received(Manager, Step);
		}

		UQuestStepGateTestObjective* ObjectiveOf(const UQuestStep* Step) const
		{
			return Cast<UQuestStepGateTestObjective>(LiveObjective(Step));
		}
		UQuestStepGateTestCounter* CounterOf(const UQuestStep* Step) const
		{
			return Cast<UQuestStepGateTestCounter>(LiveObjective(Step));
		}

		/** Gives Gated a counting objective that needs this many units, registers the questline, and starts Gated. Null if that failed. */
		UQuestStepGateTestCounter* StartCounter(FAutomationTestBase& Test, const int32 UnitsNeeded)
		{
			FQuestStepGateTestAccess::SetObjectiveClass(Gated, UQuestStepGateTestCounter::StaticClass());
			FQuestStepGateTestAccess::SetNumberOfElements(Gated, UnitsNeeded);
			Register();
			if (!StartLive(Test, Gated)) return nullptr;
			UQuestStepGateTestCounter* Counter = CounterOf(Gated);
			if (Test.TestNotNull(TEXT("Gated's live counter"), Counter)) { Counter->DoneTag = TAG_StepGate_Done; }
			return Counter;
		}

		void RequestActivation(const FGameplayTag Tag)
		{
			Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(Tag, FQuestObjectiveActivationParams()));
		}
		void FireTrigger(const FGameplayTag Tag) { Signals->PublishMessage(Tag, FQuestTriggerFiredEvent(nullptr)); }
		void Block(const FGameplayTag Tag, const bool bInnerGraphs = true, const bool bAlsoDeactivate = false)
		{
			Signals->PublishMessage(Tag_Channel_QuestBlockRequest,
				FQuestBlockRequestEvent(Tag, EDeactivationSource::External, FQuestEventPayload(), bAlsoDeactivate, bInnerGraphs));
		}
		void ClearBlock(const FGameplayTag Tag, const bool bInnerGraphs = true)
		{
			Signals->PublishMessage(Tag_Channel_QuestClearBlockRequest,
				FQuestClearBlockRequestEvent(Tag, EDeactivationSource::External, FQuestEventPayload(), bInnerGraphs));
		}
		void Deactivate(const FGameplayTag Tag)
		{
			Signals->PublishMessage(Tag_Channel_QuestDeactivateRequest, FQuestDeactivateRequestEvent(Tag, EDeactivationSource::External));
		}

		/** Deactivate Quest with Deactivate Inner Graphs on, through the Blueprint call. */
		void DeactivateWithInnerGraphs(const FGameplayTag Tag)
		{
			USimpleQuestBlueprintLibrary::DeactivateQuest(World.GetTestWorld(), Tag, FQuestEventPayload(), true);
		}

		/**
		 * Puts an actor in the world with a Quest Giver Component that gives these. It registers as one does in a game, on the tick after
		 * its actor begins play. Once per fixture, because a timer manager ticks once a frame.
		 */
		UQuestGiverComponent* PlaceGiver(const TArray<FGameplayTag>& Gives)
		{
			AActor* Owner = World.GetTestWorld()->SpawnActor<AActor>();
			UQuestGiverComponent* Giver = NewObject<UQuestGiverComponent>(Owner);
			Giver->OnQuestGiven.AddDynamic(Listener.Get(), &UQuestStepGateTestListener::OnGiven);
			Giver->OnGiveRefused.AddDynamic(Listener.Get(), &UQuestStepGateTestListener::OnGiveRefused);
			Giver->OnGiveAvailabilityChanged.AddDynamic(Listener.Get(), &UQuestStepGateTestListener::OnGiveAvailabilityChanged);
			Giver->AddTagsToGive(FGameplayTagContainer::CreateFromArray(Gives));
			Giver->RegisterComponent();
			Owner->DispatchBeginPlay();
			World.GetTestWorld()->GetTimerManager().Tick(0.1f);
			return Giver;
		}

		/** What the Resolve Quest node publishes. Details is what its caller passes along with the outcome. */
		void Resolve(const FGameplayTag Tag, const FGameplayTag Outcome, const bool bForce = false,
			const FQuestEventPayload& Details = FQuestEventPayload())
		{
			Signals->PublishMessage(Tag_Channel_QuestResolveRequest, FQuestResolveRequestEvent(Tag, Outcome, bForce, Details));
		}

		/** Completes a Step's objective on its own, as one that takes no input from a Trigger component does. */
		bool CompleteObjective(FAutomationTestBase& Test, const UQuestStep* Step)
		{
			UQuestStepGateTestObjective* Objective = ObjectiveOf(Step);
			if (!Test.TestNotNull(TEXT("the Step's live test objective"), Objective)) return false;
			Objective->CompleteNow(TAG_StepGate_Done);
			return true;
		}
	};

	/**
	 * The same questline with a Quest in it. Chapter holds the Step Inner and another Quest, Nested, which holds the Step Deep. Each
	 * test picks what a Quest starts, with AddEntry.
	 */
	struct FChapterFixture : FChapterTags, FFixture
	{
		UQuest* Chapter = nullptr;
		UQuest* Nested = nullptr;
		UQuestStep* Inner = nullptr;
		UQuestStep* Deep = nullptr;

		bool Build(FAutomationTestBase& Test)
		{
			if (!FFixture::Build(Test)) return false;
			for (const FGameplayTag Tag : { TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested, TAG_StepGate_Deep, TAG_StepGate_Linked })
			{
				if (!HasEveryStateFact(Test, Tag)) return false;
			}

			Chapter = AddQuest(TAG_StepGate_Chapter);
			Nested  = AddQuest(TAG_StepGate_Nested);
			Inner   = AddStep(TAG_StepGate_Inner);
			Deep    = AddStep(TAG_StepGate_Deep);
			FQuestStepGateTestAccess::PutInside(Inner, TAG_StepGate_Inner, Chapter, TAG_StepGate_Chapter);
			FQuestStepGateTestAccess::PutInside(Deep, TAG_StepGate_Deep, Nested, TAG_StepGate_Nested);
			FQuestStepGateTestAccess::PutInside(Deep, TAG_StepGate_Deep, Chapter, TAG_StepGate_Chapter);
			return true;
		}

		UQuest* AddQuest(const FGameplayTag QuestTag)
		{
			UQuest* Quest = NewObject<UQuest>(Graph.Get());
			FQuestStepGateTestAccess::AddNode(Graph.Get(), QuestTag, Quest);
			return Quest;
		}
	};
}

/**
 * A Step's completion waits for its prerequisites under either gate setting. The objective completes on its own, never through
 * a Trigger component - the case Gate Progression used to let through, because its only check was on trigger fires.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_CompletionWaitsUnderEitherSetting,
	"SimpleQuest.StepGate.CompletionWaitsForPrerequisitesUnderEitherSetting", QuestStepGateTest::Flags)
bool FQuestStepGate_CompletionWaitsUnderEitherSetting::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const EPrerequisiteGateMode Mode : { EPrerequisiteGateMode::GatesProgression, EPrerequisiteGateMode::GatesCompletion })
	{
		const FString Setting = StaticEnum<EPrerequisiteGateMode>()->GetNameStringByValue(static_cast<int64>(Mode));
		const auto Label = [&Setting](const TCHAR* Claim) { return FString::Printf(TEXT("%s: %s"), *Setting, Claim); };

		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::SetGateMode(F.Gated, Mode);
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		if (!F.StartLive(*this, F.Gated) || !F.CompleteObjective(*this, F.Gated)) return false;

		TestFalse(*Label(TEXT("Gated completed while its prerequisite was unmet")), F.IsCompleted(TAG_StepGate_Gated));
		TestTrue(*Label(TEXT("the manager holds Gated's completion")), F.IsHolding(TAG_StepGate_Gated));
		TestEqual(*Label(TEXT("COMPLETED events for Gated while its prerequisite was unmet")), F.Listener->Count(TEXT("Ended")), 0);

		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestTrue(*Label(TEXT("Gated completed once its prerequisite held")), F.IsCompleted(TAG_StepGate_Gated));
		TestEqual(*Label(TEXT("COMPLETED events for Gated")), F.Listener->Count(TEXT("Ended")), 1);
	}
	return true;
}

/**
 * A given Step keeps gating after the give. The give checked its prerequisites once; when they stop holding while it runs,
 * Gate Progression refuses its Trigger component fires again, exactly as it would for a Step no Giver offered.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_GivenStepRefusesFires,
	"SimpleQuest.StepGate.GivenStepRefusesFiresAfterPrerequisitesLapse", QuestStepGateTest::Flags)
bool FQuestStepGate_GivenStepRefusesFires::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::SetGateMode(F.Gated, EPrerequisiteGateMode::GatesProgression);
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);   // met, so the give is accepted
	if (!F.StartGiven(*this, F.Gated)) return false;
	UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
	if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;

	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	F.FireTrigger(TAG_StepGate_Gated);
	TestEqual(TEXT("trigger fires that reached Gated's objective after its prerequisite lapsed"), Objective->FiresReceived, 0);
	TestEqual(TEXT("Progress Refused events for Gated naming an unmet prerequisite"),
		F.Listener->RefusalsFor(EQuestActivationBlocker::PrereqUnmet), 1);

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	const int32 FiresBeforeRetry = Objective->FiresReceived;
	F.FireTrigger(TAG_StepGate_Gated);
	TestEqual(TEXT("trigger fires that reached Gated's objective once its prerequisite held again"),
		Objective->FiresReceived - FiresBeforeRetry, 1);
	return true;
}

/** The same for completion: a given Step whose prerequisites lapse holds what its objective completes on its own. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_GivenStepCompletionWaits,
	"SimpleQuest.StepGate.GivenStepCompletionWaitsAfterPrerequisitesLapse", QuestStepGateTest::Flags)
bool FQuestStepGate_GivenStepCompletionWaits::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::SetGateMode(F.Gated, EPrerequisiteGateMode::GatesCompletion);
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	if (!F.StartGiven(*this, F.Gated)) return false;

	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	if (!F.CompleteObjective(*this, F.Gated)) return false;
	TestFalse(TEXT("Gated completed after its prerequisite lapsed"), F.IsCompleted(TAG_StepGate_Gated));
	TestTrue(TEXT("the manager holds Gated's completion"), F.IsHolding(TAG_StepGate_Gated));

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestTrue(TEXT("Gated completed once its prerequisite held again"), F.IsCompleted(TAG_StepGate_Gated));
	return true;
}

/**
 * A completion held on another Step's outcome waits for that Step's hold too. Source completing meets the prerequisite, but a
 * hold on Source pauses what flows out of it, so the prerequisite reads as held, not met. Releasing the hold is what lets
 * Gated complete - no other event is coming to wake it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_HeldSourceKeepsCompletionWaiting,
	"SimpleQuest.StepGate.HeldSourceKeepsTheCompletionWaiting", QuestStepGateTest::Flags)
bool FQuestStepGate_HeldSourceKeepsCompletionWaiting::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddPathLeaf(TAG_StepGate_Source.GetTagName(), TAG_StepGate_Done.GetTagName());
	F.Register();
	if (!F.StartLive(*this, F.Gated) || !F.StartLive(*this, F.Source)) return false;
	if (!F.CompleteObjective(*this, F.Gated)) return false;
	if (!TestTrue(TEXT("the manager holds Gated's completion before Source completes"), F.IsHolding(TAG_StepGate_Gated))) return false;

	const FQuestAdvancementHold Hold = FQuestStepGateTestAccess::Hold(F.Manager, TAG_StepGate_Source);
	if (!F.CompleteObjective(*this, F.Source)) return false;
	// A precondition: a hold pauses what flows out of Source, not Source itself.
	if (!TestTrue(TEXT("Source completed while a hold named it"), F.IsCompleted(TAG_StepGate_Source))) return false;
	TestFalse(TEXT("Gated completed while Source was held"), F.IsCompleted(TAG_StepGate_Gated));
	TestTrue(TEXT("the manager holds Gated's completion while Source is held"), F.IsHolding(TAG_StepGate_Gated));

	FQuestStepGateTestAccess::Release(F.Manager, Hold);
	TestTrue(TEXT("Gated completed once the hold on Source was released"), F.IsCompleted(TAG_StepGate_Gated));
	return true;
}

/**
 * A held completion that something else ended never fires. TryFireAllDeferredCompletions walks a snapshot of the held Steps,
 * and one Step's chain can deactivate another partway through the walk; the walk still reaches it. This asks for the dropped
 * Step's completion directly, which is what the walk does.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_DroppedCompletionNeverFires,
	"SimpleQuest.StepGate.DroppedCompletionNeverFires", QuestStepGateTest::Flags)
bool FQuestStepGate_DroppedCompletionNeverFires::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	if (!F.StartLive(*this, F.Gated) || !F.CompleteObjective(*this, F.Gated)) return false;
	if (!TestTrue(TEXT("the manager holds Gated's completion"), F.IsHolding(TAG_StepGate_Gated))) return false;

	F.Deactivate(TAG_StepGate_Gated);
	TestFalse(TEXT("the manager holds Gated's completion after Gated was deactivated"), F.IsHolding(TAG_StepGate_Gated));

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	FQuestStepGateTestAccess::TryFireHeldCompletion(F.Manager, TAG_StepGate_Gated);
	TestFalse(TEXT("Gated completed after its held completion was dropped"), F.IsCompleted(TAG_StepGate_Gated));
	TestEqual(TEXT("COMPLETED events for Gated"), F.Listener->Count(TEXT("Ended")), 0);
	return true;
}

/**
 * Blocked means no progress at all. A Blocked Step refuses its Trigger component fires, and it refuses to complete when its
 * objective finishes on its own. Neither is saved for later: clearing the block replays nothing. The objective is still running,
 * so the next time it finishes, the Step completes.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockedStepCompletesOnlyAfterClear,
	"SimpleQuest.StepGate.BlockedStepCompletesOnlyAfterClear", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockedStepCompletesOnlyAfterClear::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	if (!F.StartLive(*this, F.Gated)) return false;
	F.Block(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated is Blocked"), F.IsBlocked(TAG_StepGate_Gated))) return false;

	F.FireTrigger(TAG_StepGate_Gated);
	UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
	if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;
	TestEqual(TEXT("trigger fires that reached Gated's objective while it was Blocked"), Objective->FiresReceived, 0);
	const int32 RefusalsAfterTheFire = F.Listener->RefusalsFor(EQuestActivationBlocker::Blocked);
	TestEqual(TEXT("Progress Refused events naming Blocked for the trigger fire"), RefusalsAfterTheFire, 1);

	if (!F.CompleteObjective(*this, F.Gated)) return false;
	TestFalse(TEXT("Gated completed while Blocked"), F.IsCompleted(TAG_StepGate_Gated));
	TestFalse(TEXT("the manager holds the refused completion"), F.IsHolding(TAG_StepGate_Gated));
	TestEqual(TEXT("Progress Refused events naming Blocked for the completion"),
		F.Listener->RefusalsFor(EQuestActivationBlocker::Blocked) - RefusalsAfterTheFire, 1);
	TestTrue(TEXT("Gated is Live while Blocked"), F.IsLive(TAG_StepGate_Gated));

	F.ClearBlock(TAG_StepGate_Gated);
	TestFalse(TEXT("clearing the block completed Gated"), F.IsCompleted(TAG_StepGate_Gated));
	if (!F.CompleteObjective(*this, F.Gated)) return false;
	TestTrue(TEXT("Gated completed when its objective finished again after the clear"), F.IsCompleted(TAG_StepGate_Gated));
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("ProgressRefused, ProgressRefused, Unblocked, Ended")));
	return true;
}

/** An objective's own input, sent through Request Progress, gets the same answer from the Step as a Trigger component's fire. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_OwnInputMeetsTheSameGate,
	"SimpleQuest.StepGate.OwnInputMeetsTheSameGateAsATriggerFire", QuestStepGateTest::Flags)
bool FQuestStepGate_OwnInputMeetsTheSameGate::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	using EMode = EPrerequisiteGateMode;
	using EReason = EQuestActivationBlocker;
	struct FGateCase
	{
		const TCHAR* Name;
		EMode Mode;
		bool bDoorOpen;
		bool bBlocked;
		bool bPasses;
		EReason Refusal;   // read only when bPasses is false
	};
	const FGateCase Cases[] = {
		{ TEXT("Blocked"),                                   EMode::GatesCompletion,  true,  true,  false, EReason::Blocked },
		{ TEXT("prerequisite unmet under Gate Progression"), EMode::GatesProgression, false, false, false, EReason::PrereqUnmet },
		{ TEXT("prerequisite unmet under Gate Completion"),  EMode::GatesCompletion,  false, false, true,  EReason::PrereqUnmet },
		{ TEXT("nothing in the way"),                        EMode::GatesProgression, true,  false, true,  EReason::PrereqUnmet },
	};

	for (const FGateCase& Case : Cases)
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::SetGateMode(F.Gated, Case.Mode);
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		if (Case.bDoorOpen) { F.WorldState->AddFact(TAG_StepGate_DoorOpen); }
		if (!F.StartLive(*this, F.Gated)) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
		if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;
		if (Case.bBlocked) { F.Block(TAG_StepGate_Gated); }
		if (!TestTrue(TEXT("Gated is Blocked only when the case says so"), F.IsBlocked(TAG_StepGate_Gated) == Case.bBlocked)) return false;

		const auto CheckOneUnit = [&](const TCHAR* Source, TFunctionRef<void()> Send)
		{
			const auto Refusals = [&]() { return Case.bPasses ? F.Listener->RefusalReasons.Num() : F.Listener->RefusalsFor(Case.Refusal); };
			const int32 ReceivedBefore = Objective->FiresReceived;
			const int32 RefusedBefore = Refusals();
			Send();
			TestEqual(*FString::Printf(TEXT("%s, %s: units that reached the objective"), Case.Name, Source),
				Objective->FiresReceived - ReceivedBefore, Case.bPasses ? 1 : 0);
			TestEqual(*FString::Printf(TEXT("%s, %s: Progress Refused events"), Case.Name, Source),
				Refusals() - RefusedBefore, Case.bPasses ? 0 : 1);
		};

		CheckOneUnit(TEXT("trigger fire"), [&F]() { F.FireTrigger(TAG_StepGate_Gated); });
		bool bWentThrough = false;
		CheckOneUnit(TEXT("own input"), [Objective, &bWentThrough]() { bWentThrough = Objective->RequestNow(); });
		TestTrue(*FString::Printf(TEXT("%s: Request Progress returns whether the unit went through"), Case.Name), bWentThrough == Case.bPasses);
	}
	return true;
}

/** A Blocked Step publishes no PROGRESS. What its objective reports is refused before any subscriber hears it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockRefusesAProgressReport,
	"SimpleQuest.StepGate.BlockRefusesAProgressReport", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockRefusesAProgressReport::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	F.ListenToProgress();
	if (!F.StartLive(*this, F.Gated)) return false;
	UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
	if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;

	Objective->ReportNow();
	F.Block(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated is Blocked"), F.IsBlocked(TAG_StepGate_Gated))) return false;
	Objective->ReportNow();
	F.ClearBlock(TAG_StepGate_Gated);
	Objective->ReportNow();

	TestEqual(TEXT("Progress Refused events naming Blocked"), F.Listener->RefusalsFor(EQuestActivationBlocker::Blocked), 1);
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Progress, ProgressRefused, Unblocked, Progress")));
	return true;
}

/** A refused unit leaves the shipped counter where it was, even when the objective calls Add Progress without asking first. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_RefusedUnitLeavesTheCount,
	"SimpleQuest.StepGate.RefusedUnitLeavesTheCount", QuestStepGateTest::Flags)
bool FQuestStepGate_RefusedUnitLeavesTheCount::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestCounter* Counter = F.StartCounter(*this, 3);
		if (!Counter) return false;
		Counter->CountNow();
		if (!TestEqual(TEXT("Blocked: the count before the block"), Counter->GetCurrentElements(), 1)) return false;

		F.Block(TAG_StepGate_Gated);
		Counter->CountNow();
		TestEqual(TEXT("Blocked: the count after Add Progress"), Counter->GetCurrentElements(), 1);
		Counter->SetCurrentElements(2);
		TestEqual(TEXT("Blocked: the count after Set Current Elements"), Counter->GetCurrentElements(), 1);
		TestEqual(TEXT("Blocked: Progress Refused events naming it"), F.Listener->RefusalsFor(EQuestActivationBlocker::Blocked), 2);

		F.ClearBlock(TAG_StepGate_Gated);
		Counter->CountNow();
		TestEqual(TEXT("Blocked: the count after Add Progress once the block is cleared"), Counter->GetCurrentElements(), 2);
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::SetGateMode(F.Gated, EPrerequisiteGateMode::GatesProgression);
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		UQuestStepGateTestCounter* Counter = F.StartCounter(*this, 3);
		if (!Counter) return false;
		Counter->CountNow();
		TestEqual(TEXT("prerequisite unmet under Gate Progression: the count after Add Progress"), Counter->GetCurrentElements(), 0);
		TestEqual(TEXT("prerequisite unmet under Gate Progression: Progress Refused events naming it"),
			F.Listener->RefusalsFor(EQuestActivationBlocker::PrereqUnmet), 1);
	}
	return true;
}

/**
 * A block can land in the middle of a unit: PROGRESS goes out before the completion, and a subscriber can block the Step from
 * inside it. The completion is refused, and the objective has to be able to finish later, or the Step could never complete.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockDuringTheLastUnit,
	"SimpleQuest.StepGate.BlockDuringTheLastUnitLeavesTheStepCompletable", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockDuringTheLastUnit::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.ListenToProgress();
	UQuestStepGateTestCounter* Counter = F.StartCounter(*this, 1);
	if (!Counter) return false;

	F.Listener->AnswerProgress = [&F]() { F.Block(TAG_StepGate_Gated); };
	TestFalse(TEXT("Add Progress says the objective completed when the block landed first"), Counter->CountNow());
	F.Listener->AnswerProgress = nullptr;
	if (!TestTrue(TEXT("Gated is Blocked"), F.IsBlocked(TAG_StepGate_Gated))) return false;
	TestFalse(TEXT("Gated completed while Blocked"), F.IsCompleted(TAG_StepGate_Gated));

	F.ClearBlock(TAG_StepGate_Gated);
	TestFalse(TEXT("clearing the block completed Gated"), F.IsCompleted(TAG_StepGate_Gated));
	if (!TestNotNull(TEXT("Gated's live counter after the refused completion"), F.CounterOf(F.Gated))) return false;
	TestTrue(TEXT("Add Progress says the objective completed on the next unit"), Counter->CountNow());
	TestTrue(TEXT("Gated completed on the next unit"), F.IsCompleted(TAG_StepGate_Gated));
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Progress, ProgressRefused, Unblocked, Progress, Ended")));
	return true;
}

/**
 * A Trigger component hears back about its own fires. Progress the objective makes on its own input isn't credited to whichever
 * component fired last, even when the objective passes along a context it saved from that fire.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_OwnInputCreditsNoTrigger,
	"SimpleQuest.StepGate.OwnInputCreditsNoTrigger", QuestStepGateTest::Flags)
bool FQuestStepGate_OwnInputCreditsNoTrigger::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.ListenToProgress();
	UQuestStepGateTestCounter* Counter = F.StartCounter(*this, 5);
	if (!Counter) return false;

	UQuestTriggerComponent* Trigger = NewObject<UQuestTriggerComponent>(GetTransientPackage());
	F.Signals->PublishMessage(TAG_StepGate_Gated, FQuestTriggerFiredEvent(nullptr, nullptr, FInstancedStruct(), Trigger));
	FQuestObjectiveTriggerContext SavedFromTheFire;
	SavedFromTheFire.OriginatingTriggerComponent = Trigger;
	Counter->RequestNow(SavedFromTheFire);

	if (!TestEqual(TEXT("Progress events for Gated"), F.Listener->ProgressTriggers.Num(), 2)) return false;
	TestTrue(TEXT("the trigger fire's progress credits the component that fired"), F.Listener->ProgressTriggers[0].Get() == Trigger);
	TestNull(TEXT("the component credited with the objective's own progress"), F.Listener->ProgressTriggers[1].Get());
	return true;
}

/** A completion held by both a block and a prerequisite waits for both, whichever clears first. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockAndPrerequisitesMustBothClear,
	"SimpleQuest.StepGate.BlockAndPrerequisitesMustBothClear", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockAndPrerequisitesMustBothClear::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	// Both orders start the same: a completion held on an unmet prerequisite, then the Step is Blocked on top of it.
	const auto HoldThenBlock = [this](FFixture& F) -> bool
	{
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		if (!F.StartLive(*this, F.Gated) || !F.CompleteObjective(*this, F.Gated)) return false;
		if (!TestTrue(TEXT("the manager holds Gated's completion before the block"), F.IsHolding(TAG_StepGate_Gated))) return false;
		F.Block(TAG_StepGate_Gated);
		return TestTrue(TEXT("Gated is Blocked"), F.IsBlocked(TAG_StepGate_Gated));
	};

	{
		FFixture F;
		if (!HoldThenBlock(F)) return false;
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestFalse(TEXT("prerequisite first: Gated completed while still Blocked"), F.IsCompleted(TAG_StepGate_Gated));
		TestTrue(TEXT("prerequisite first: the manager holds Gated's completion"), F.IsHolding(TAG_StepGate_Gated));
		F.ClearBlock(TAG_StepGate_Gated);
		TestTrue(TEXT("prerequisite first: Gated completed once the block was cleared"), F.IsCompleted(TAG_StepGate_Gated));
	}
	{
		FFixture F;
		if (!HoldThenBlock(F)) return false;
		F.ClearBlock(TAG_StepGate_Gated);
		TestFalse(TEXT("block first: Gated completed with its prerequisite unmet"), F.IsCompleted(TAG_StepGate_Gated));
		TestTrue(TEXT("block first: the manager holds Gated's completion"), F.IsHolding(TAG_StepGate_Gated));
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestTrue(TEXT("block first: Gated completed once its prerequisite held"), F.IsCompleted(TAG_StepGate_Gated));
	}
	return true;
}

/** Under NOT(fact), the fact going away is what meets the prerequisite, so a held completion has to wake on a removal too. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_NotPrerequisiteWakesOnRemoval,
	"SimpleQuest.StepGate.NotPrerequisiteWakesOnFactRemoval", QuestStepGateTest::Flags)
bool FQuestStepGate_NotPrerequisiteWakesOnRemoval::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FPrerequisiteExpression& Prerequisites = FQuestStepGateTestAccess::Prerequisites(F.Gated);
	const int32 NotIndex = Prerequisites.AddNot();
	Prerequisites.AddCombinatorChild(NotIndex, Prerequisites.AddFactLeaf(TAG_StepGate_DoorOpen));
	Prerequisites.RootIndex = NotIndex;
	F.Register();
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	if (!F.StartLive(*this, F.Gated) || !F.CompleteObjective(*this, F.Gated)) return false;
	if (!TestTrue(TEXT("the manager holds Gated's completion while the door is open"), F.IsHolding(TAG_StepGate_Gated))) return false;

	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	TestTrue(TEXT("Gated completed once the door was closed"), F.IsCompleted(TAG_StepGate_Gated));
	return true;
}

/** With no Giver, Block refuses the activation itself. Clearing the block replays nothing; only a fresh start makes the Step Live. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockRefusesActivationWithoutAGiver,
	"SimpleQuest.StepGate.BlockRefusesActivationWithoutAGiver", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockRefusesActivationWithoutAGiver::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	F.ListenToTheOffer();
	F.Block(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated is Blocked"), F.IsBlocked(TAG_StepGate_Gated))) return false;

	F.RequestActivation(TAG_StepGate_Gated);
	TestEqual(TEXT("Activation Failed events for Gated naming Blocked"), F.Listener->ActivationFailuresFor(EQuestActivationBlocker::Blocked), 1);
	F.ClearBlock(TAG_StepGate_Gated);
	TestFalse(TEXT("clearing the block made Gated Live"), F.IsLive(TAG_StepGate_Gated));

	F.RequestActivation(TAG_StepGate_Gated);
	TestTrue(TEXT("a fresh start after the clear makes Gated Live"), F.IsLive(TAG_StepGate_Gated));
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Blocked, ActivationFailed, Unblocked, Activated, Started")));
	return true;
}

/**
 * With a Giver, Block refuses the give and leaves the offer alone, as an unmet prerequisite does. A Step Blocked before it's
 * offered still waits for its Giver, but isn't Enabled and can't be given. Clearing the block makes it ready, and the refused
 * give stays refused: the player gives again.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockGatesTheGiveNotTheOffer,
	"SimpleQuest.StepGate.BlockGatesTheGiveNotTheOffer", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockGatesTheGiveNotTheOffer::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	F.ListenToTheOffer();
	F.Block(TAG_StepGate_Gated);
	F.Offer(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated waits for its Giver while Blocked"), F.IsPendingGiver(TAG_StepGate_Gated))) return false;
	TestFalse(TEXT("Gated reads as Enabled while Blocked"), F.IsEnabled(TAG_StepGate_Gated));

	AddExpectedMessagePlain(TEXT("refused - "), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	F.Give(TAG_StepGate_Gated);
	TestEqual(TEXT("Give Blocked events for Gated naming Blocked"), F.Listener->GiveRefusalsFor(EQuestActivationBlocker::Blocked), 1);
	TestTrue(TEXT("Gated still waits for its Giver after the refused give"), F.IsPendingGiver(TAG_StepGate_Gated));

	F.ClearBlock(TAG_StepGate_Gated);
	TestTrue(TEXT("Gated reads as Enabled once the block is cleared"), F.IsEnabled(TAG_StepGate_Gated));
	TestFalse(TEXT("clearing the block replayed the refused give"), F.IsLive(TAG_StepGate_Gated));

	F.Give(TAG_StepGate_Gated);
	TestTrue(TEXT("Gated went Live when given after the clear"), F.IsLive(TAG_StepGate_Gated));
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Blocked, Activated, GiveBlocked, Unblocked, Enabled, Started")));
	return true;
}

/**
 * A questline placed twice has two copies of each Step, and they share a tag that a Giver can name. Gated and Source stand for two such
 * copies. A give starts the copy that is on offer. The other one takes no part, whatever state it is in: it doesn't start, and it doesn't
 * get in the way. With both on offer, a give starts each one that is ready. What a UI or a late subscriber reads agrees with that.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_GiveStartsOnlyWhatIsOnOffer,
	"SimpleQuest.StepGate.AGiveStartsOnlyTheCopiesOnOffer", QuestStepGateTest::Flags)
bool FQuestStepGate_GiveStartsOnlyWhatIsOnOffer::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	const auto GiveSource = [](FChapterFixture& F) { F.RequestActivation(TAG_StepGate_Source); F.Give(TAG_StepGate_Linked); };
	struct FOtherCopy
	{
		const TCHAR* State;
		TFunction<void(FChapterFixture&)> Prepare;
		bool bRunning = false;
	};
	const FOtherCopy OtherCopies[] = {
		{ TEXT("never reached"), [](FChapterFixture&) {} },
		{ TEXT("running"),       GiveSource, true },
		{ TEXT("running, its prerequisites unmet"), [=](FChapterFixture& F)
			{ F.WorldState->AddFact(TAG_StepGate_DoorOpen); GiveSource(F); F.WorldState->RemoveFact(TAG_StepGate_DoorOpen); }, true },
		{ TEXT("finished"),      [=](FChapterFixture& F) { GiveSource(F); F.ObjectiveOf(F.Source)->CompleteNow(TAG_StepGate_Done); } },
		{ TEXT("deactivated"),   [=](FChapterFixture& F) { GiveSource(F); F.Deactivate(TAG_StepGate_Source); } },
		{ TEXT("Blocked"),       [](FChapterFixture& F) { F.Block(TAG_StepGate_Source); } },
	};
	for (const FOtherCopy& Other : OtherCopies)
	{
		const auto Label = [&Other](const TCHAR* Claim) { return FString::Printf(TEXT("the other copy %s: %s"), Other.State, Claim); };
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		for (const FGameplayTag& Copy : { TAG_StepGate_Gated, TAG_StepGate_Source }) { FAccess::ShareTag(F.Graph.Get(), Copy, TAG_StepGate_Linked); }
		if (FCString::Strstr(Other.State, TEXT("unmet"))) { FAccess::Prerequisites(F.Source).AddFactLeaf(TAG_StepGate_DoorOpen); }
		F.Register();
		F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Linked));
		Other.Prepare(F);
		if (!TestEqual(*Label(TEXT("it is running before the give")), F.IsLive(TAG_StepGate_Source), Other.bRunning)) return false;
		const int32 StartsBefore = F.StartsOf(TAG_StepGate_Source);

		F.RequestActivation(TAG_StepGate_Gated);
		if (!TestTrue(*Label(TEXT("this copy waits for the Giver")), F.IsPendingGiver(TAG_StepGate_Gated))) return false;
		TestTrue(*Label(TEXT("the tag they share reads as Enabled")), F.IsEnabled(TAG_StepGate_Linked));
		TestEqual(*Label(TEXT("what stands in the way of a give")), F.QuestState->QueryQuestActivationBlockers(TAG_StepGate_Linked).Num(), 0);

		F.Give(TAG_StepGate_Linked);
		TestTrue(*Label(TEXT("this copy started")), F.IsLive(TAG_StepGate_Gated));
		TestEqual(*Label(TEXT("times the other one started because of it")), F.StartsOf(TAG_StepGate_Source) - StartsBefore, 0);
		TestEqual(*Label(TEXT("it is running after the give")), F.IsLive(TAG_StepGate_Source), Other.bRunning);
	}
	{
		// Two copies on offer were both given, so both start.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		for (const FGameplayTag& Copy : { TAG_StepGate_Gated, TAG_StepGate_Source }) { FAccess::ShareTag(F.Graph.Get(), Copy, TAG_StepGate_Linked); }
		F.Register();
		F.Offer(TAG_StepGate_Linked);
		for (const FGameplayTag& Copy : { TAG_StepGate_Gated, TAG_StepGate_Source }) { F.RequestActivation(Copy); }
		F.Give(TAG_StepGate_Linked);
		TestTrue(TEXT("both on offer: this copy started"), F.IsLive(TAG_StepGate_Gated));
		TestTrue(TEXT("both on offer: the other copy started"), F.IsLive(TAG_StepGate_Source));
	}
	{
		// With both on offer and one of them Blocked, the other starts. A second give is refused, for the reason the Blocked one has.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		for (const FGameplayTag& Copy : { TAG_StepGate_Gated, TAG_StepGate_Source }) { FAccess::ShareTag(F.Graph.Get(), Copy, TAG_StepGate_Linked); }
		F.Register();
		F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Linked));
		for (const FGameplayTag& Copy : { TAG_StepGate_Gated, TAG_StepGate_Source }) { F.RequestActivation(Copy); }
		F.Block(TAG_StepGate_Source);
		F.Give(TAG_StepGate_Linked);
		TestTrue(TEXT("one Blocked: the ready copy started"), F.IsLive(TAG_StepGate_Gated));
		TestFalse(TEXT("one Blocked: the Blocked copy started"), F.IsLive(TAG_StepGate_Source));
		TestTrue(TEXT("one Blocked: it still waits for the Giver"), F.IsPendingGiver(TAG_StepGate_Source));
		TestFalse(TEXT("one Blocked: the tag they share reads as Enabled after the give"), F.IsEnabled(TAG_StepGate_Linked));

		AddExpectedMessagePlain(TEXT("refused - 1 blocker"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		F.Give(TAG_StepGate_Linked);
		const TArray<FQuestActivationBlocker> Why = F.QuestState->QueryQuestActivationBlockers(TAG_StepGate_Linked);
		TestTrue(TEXT("one Blocked: Blocked is the only reason the second give was refused"), Why.Num() == 1 && Why[0].Reason == EQuestActivationBlocker::Blocked);
	}
	{
		// The other copy is the original: loaded, but its questline was never started. The tag they share is its own.
		FFixture F;
		if (!F.Build(*this)) return false;
		FAccess::ShareTag(F.Graph.Get(), TAG_StepGate_Gated, TAG_StepGate_Source);
		F.Register();
		F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Source));
		F.RequestActivation(TAG_StepGate_Gated);
		F.Give(TAG_StepGate_Source);
		TestTrue(TEXT("the other copy is the original: this copy started"), F.IsLive(TAG_StepGate_Gated));
		TestNull(TEXT("the other copy is the original: the objective it is running"), F.LiveObjective(F.Source));
	}
	return true;
}

/** The tag two copies share says what either of them is. A copy that completes takes back only its own part of that. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_CompletingLeavesTheOtherCopysState,
	"SimpleQuest.StepGate.ACopyThatCompletesLeavesTheOtherCopysState", QuestStepGateTest::Flags)
bool FQuestStepGate_CompletingLeavesTheOtherCopysState::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const bool bRunningOneCompletes : { true, false })
	{
		const auto Label = [bRunningOneCompletes](const TCHAR* Claim)
		{
			return FString::Printf(TEXT("%s: %s"), bRunningOneCompletes ? TEXT("the running copy completes") : TEXT("the offered copy is resolved"), Claim);
		};
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		for (const FGameplayTag& Copy : { TAG_StepGate_Gated, TAG_StepGate_Source }) { FQuestStepGateTestAccess::ShareTag(F.Graph.Get(), Copy, TAG_StepGate_Linked); }
		F.Register();
		F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Linked));
		F.RequestActivation(TAG_StepGate_Source);
		F.Give(TAG_StepGate_Linked);
		F.RequestActivation(TAG_StepGate_Gated);
		const bool bAsPlanned = F.IsLive(TAG_StepGate_Source) && F.IsPendingGiver(TAG_StepGate_Gated);
		const bool bSharedSaysBoth = F.IsLive(TAG_StepGate_Linked) && F.IsPendingGiver(TAG_StepGate_Linked);
		if (!TestTrue(*Label(TEXT("one runs, the other is on offer, and the shared tag says both")), bAsPlanned && bSharedSaysBoth)) return false;

		if (bRunningOneCompletes) F.ObjectiveOf(F.Source)->CompleteNow(TAG_StepGate_Done);
		else F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		TestEqual(*Label(TEXT("the shared tag says one is on offer")), F.IsPendingGiver(TAG_StepGate_Linked), bRunningOneCompletes);
		TestEqual(*Label(TEXT("the shared tag says one is running")), F.IsLive(TAG_StepGate_Linked), !bRunningOneCompletes);

		// The other one ends as well, and nothing is left behind.
		if (bRunningOneCompletes) F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		else F.ObjectiveOf(F.Source)->CompleteNow(TAG_StepGate_Done);
		TestFalse(*Label(TEXT("the shared tag says one is on offer, with both completed")), F.IsPendingGiver(TAG_StepGate_Linked));
		TestFalse(*Label(TEXT("the shared tag says one is running, with both completed")), F.IsLive(TAG_StepGate_Linked));
	}
	return true;
}

/**
 * A Quest Giver Component that gives the tag two copies share goes on offering it for as long as either copy is on offer. What its owner
 * hears, and what Give All Quests does, follow from that.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_GiverKeepsWhatAnotherCopyOffers,
	"SimpleQuest.StepGate.AGiverStillOffersWhatAnotherCopyHasOnOffer", QuestStepGateTest::Flags)
bool FQuestStepGate_GiverKeepsWhatAnotherCopyOffers::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	struct FOtherCopy
	{
		const TCHAR* Fate;
		TFunction<void(FChapterFixture&)> BeforeTheOffer;
		TFunction<void(FChapterFixture&)> AfterTheOffer;
	};
	const auto Nothing = [](FChapterFixture&) {};
	const FOtherCopy OtherCopies[] = {
		{ TEXT("deactivated"), Nothing, [](FChapterFixture& F) { F.Deactivate(TAG_StepGate_Source); } },
		{ TEXT("Blocked"),     Nothing, [](FChapterFixture& F) { F.Block(TAG_StepGate_Source); } },
		{ TEXT("resolved"),    Nothing, [](FChapterFixture& F) { F.Resolve(TAG_StepGate_Source, TAG_StepGate_Done); } },
		{ TEXT("given earlier, and now completed"), [](FChapterFixture& F) { F.Give(TAG_StepGate_Linked); },
			[](FChapterFixture& F) { F.ObjectiveOf(F.Source)->CompleteNow(TAG_StepGate_Done); } },
	};
	for (const FOtherCopy& Other : OtherCopies)
	{
		const auto Label = [&Other](const TCHAR* Claim) { return FString::Printf(TEXT("the other copy %s: %s"), Other.Fate, Claim); };
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		for (const FGameplayTag& Copy : { TAG_StepGate_Gated, TAG_StepGate_Source }) { FQuestStepGateTestAccess::ShareTag(F.Graph.Get(), Copy, TAG_StepGate_Linked); }
		F.Register();
		UQuestGiverComponent* Giver = F.PlaceGiver({ TAG_StepGate_Linked });
		F.RequestActivation(TAG_StepGate_Source);
		Other.BeforeTheOffer(F);
		F.RequestActivation(TAG_StepGate_Gated);
		if (!TestTrue(*Label(TEXT("the Giver can give the quest at first")), Giver->IsQuestEnabled(TAG_StepGate_Linked))) return false;
		const int32 LossesBefore = F.Listener->Count(TEXT("StepGateLinked Unavailable"));

		Other.AfterTheOffer(F);
		TestTrue(*Label(TEXT("the Giver still offers the quest")), Giver->IsQuestActivated(TAG_StepGate_Linked));
		TestTrue(*Label(TEXT("Can Give Any Quests")), Giver->CanGiveAnyQuests());
		TestEqual(*Label(TEXT("times the Giver's owner heard it can't be given any more")), F.Listener->Count(TEXT("StepGateLinked Unavailable")) - LossesBefore, 0);

		Giver->GiveAllQuests();
		TestTrue(*Label(TEXT("Give All Quests started this copy")), F.IsLive(TAG_StepGate_Gated));
		TestFalse(*Label(TEXT("Can Give Any Quests, with nothing left to give")), Giver->CanGiveAnyQuests());
		TestEqual(*Label(TEXT("the Giver still offers it only if the other copy waits")), Giver->IsQuestActivated(TAG_StepGate_Linked), F.IsPendingGiver(TAG_StepGate_Source));
	}
	{
		// One give starts the ready copy, and the Blocked one stays on offer. It can be given once its block is cleared.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		for (const FGameplayTag& Copy : { TAG_StepGate_Gated, TAG_StepGate_Source }) { FQuestStepGateTestAccess::ShareTag(F.Graph.Get(), Copy, TAG_StepGate_Linked); }
		F.Register();
		UQuestGiverComponent* Giver = F.PlaceGiver({ TAG_StepGate_Linked });
		for (const FGameplayTag& Copy : { TAG_StepGate_Gated, TAG_StepGate_Source }) { F.RequestActivation(Copy); }
		F.Block(TAG_StepGate_Source);
		Giver->GiveAllQuests();
		if (!TestTrue(TEXT("one Blocked: the ready copy started"), F.IsLive(TAG_StepGate_Gated))) return false;
		TestTrue(TEXT("one Blocked: the Giver still offers the quest"), Giver->IsQuestActivated(TAG_StepGate_Linked));
		TestFalse(TEXT("one Blocked: Can Give Any Quests"), Giver->CanGiveAnyQuests());

		F.ClearBlock(TAG_StepGate_Source);
		TestTrue(TEXT("block cleared: Can Give Any Quests"), Giver->CanGiveAnyQuests());
		Giver->GiveAllQuests();
		TestTrue(TEXT("block cleared: the other copy started"), F.IsLive(TAG_StepGate_Source));
		TestEqual(TEXT("block cleared: gives the Giver's owner heard about"), F.Listener->Count(TEXT("StepGateLinked Given")), 2);
		TestFalse(TEXT("both given: the Giver still offers the quest"), Giver->IsQuestActivated(TAG_StepGate_Linked));
	}
	{
		// Both ready. They start on one give, which the owner hears about once.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		for (const FGameplayTag& Copy : { TAG_StepGate_Gated, TAG_StepGate_Source }) { FQuestStepGateTestAccess::ShareTag(F.Graph.Get(), Copy, TAG_StepGate_Linked); }
		F.Register();
		UQuestGiverComponent* Giver = F.PlaceGiver({ TAG_StepGate_Linked });
		for (const FGameplayTag& Copy : { TAG_StepGate_Gated, TAG_StepGate_Source }) { F.RequestActivation(Copy); }
		Giver->GiveAllQuests();
		TestTrue(TEXT("both ready: both started"), F.IsLive(TAG_StepGate_Gated) && F.IsLive(TAG_StepGate_Source));
		TestEqual(TEXT("both ready: gives the Giver's owner heard about"), F.Listener->Count(TEXT("StepGateLinked Given")), 1);
		TestFalse(TEXT("both ready: the Giver still offers the quest"), Giver->IsQuestActivated(TAG_StepGate_Linked));
	}
	return true;
}

/** A Giver that gives both a Quest and a Step inside it doesn't take one for the other. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_GiverTellsAQuestFromAStepInside,
	"SimpleQuest.StepGate.AGiverTellsAQuestFromAStepInsideIt", QuestStepGateTest::Flags)
bool FQuestStepGate_GiverTellsAQuestFromAStepInside::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FChapterFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
	F.Register();
	UQuestGiverComponent* Giver = F.PlaceGiver({ TAG_StepGate_Chapter, TAG_StepGate_Inner });
	F.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Chapter waits for the Giver"), F.IsPendingGiver(TAG_StepGate_Chapter))) return false;
	Giver->GiveQuest(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Inner waits for the Giver, once Chapter is given"), F.IsPendingGiver(TAG_StepGate_Inner))) return false;

	TestTrue(TEXT("Is Quest Enabled for Inner"), Giver->IsQuestEnabled(TAG_StepGate_Inner));
	TestFalse(TEXT("Is Quest Enabled for Chapter, which has been given"), Giver->IsQuestEnabled(TAG_StepGate_Chapter));
	TestFalse(TEXT("Is Quest Activated for Chapter, which has been given"), Giver->IsQuestActivated(TAG_StepGate_Chapter));
	Giver->GiveAllQuests();
	TestTrue(TEXT("Give All Quests started Inner"), F.IsLive(TAG_StepGate_Inner));
	TestEqual(TEXT("gives of Chapter that were refused"), F.Listener->Count(TEXT("Chapter Refused")), 0);
	return true;
}

/**
 * A Giver's list can change while it is being worked through: a handler of On Quest Given takes the quest off it, or the list itself is
 * handed to Remove Tags From Give. The same goes for a Trigger component's list.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ComponentListsMayChangeMeanwhile,
	"SimpleQuest.StepGate.AComponentsListMayChangeWhileItIsWorkedThrough", QuestStepGateTest::Flags)
bool FQuestStepGate_ComponentListsMayChangeMeanwhile::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		const TArray<FGameplayTag> Both = { TAG_StepGate_Gated, TAG_StepGate_Source };
		UQuestGiverComponent* Giver = F.PlaceGiver(Both);
		for (const FGameplayTag& Step : Both) { F.RequestActivation(Step); }
		for (const FGameplayTag& Step : Both)
		{
			F.Listener->Answers.Add(UQuestStepGateTestListener::NameOf(Step) + TEXT(" Given"), [Giver, Step]() { Giver->RemoveTagsFromGive(FGameplayTagContainer(Step)); });
		}
		Giver->GiveAllQuests();
		TestTrue(TEXT("each quest leaves the list as it is given: both started"), F.IsLive(TAG_StepGate_Gated) && F.IsLive(TAG_StepGate_Source));
		TestEqual(TEXT("each quest leaves the list as it is given: quests left on it"), Giver->GetQuestTagsToGive().Num(), 0);
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		const TArray<FGameplayTag> Both = { TAG_StepGate_Gated, TAG_StepGate_Source };
		UQuestGiverComponent* Giver = F.PlaceGiver(Both);
		for (const FGameplayTag& Step : Both) { F.RequestActivation(Step); }
		if (!TestEqual(TEXT("quests the Giver can give"), Giver->GetEnabledQuests().Num(), 2)) return false;
		Giver->RemoveTagsFromGive(Giver->GetQuestTagsToGive());
		TestEqual(TEXT("a Giver told to stop giving its own list: quests left on it"), Giver->GetQuestTagsToGive().Num(), 0);
		TestFalse(TEXT("a Giver told to stop giving its own list: Can Give Any Quests"), Giver->CanGiveAnyQuests());

		UQuestTriggerComponent* Trigger = NewObject<UQuestTriggerComponent>(Giver->GetOwner());
		Trigger->AddTagsToTrigger(FGameplayTagContainer::CreateFromArray(Both));
		Trigger->RemoveTagsFromTrigger(Trigger->GetStepTagsToTrigger());
		TestEqual(TEXT("a Trigger told to stop watching its own list: Steps left on it"), Trigger->GetStepTagsToTrigger().Num(), 0);
	}
	return true;
}

/** A Trigger component that watches the tag two copies share still reaches the running one while the other is on offer. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_TriggerReachesTheRunningCopy,
	"SimpleQuest.StepGate.ATriggerReachesTheRunningCopyWhileAnotherIsOnOffer", QuestStepGateTest::Flags)
bool FQuestStepGate_TriggerReachesTheRunningCopy::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FChapterFixture F;
	if (!F.Build(*this)) return false;
	for (const FGameplayTag& Copy : { TAG_StepGate_Gated, TAG_StepGate_Source })
	{
		FQuestStepGateTestAccess::ShareTag(F.Graph.Get(), Copy, TAG_StepGate_Linked);
	}
	F.Register();
	F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Linked));
	F.RequestActivation(TAG_StepGate_Source);
	F.Give(TAG_StepGate_Linked);
	F.RequestActivation(TAG_StepGate_Gated);
	UQuestStepGateTestObjective* Running = F.ObjectiveOf(F.Source);
	if (!TestNotNull(TEXT("the running copy's objective"), Running)) return false;
	if (!TestTrue(TEXT("the other copy waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Gated))) return false;

	AActor* Owner = F.World.GetTestWorld()->SpawnActor<AActor>();
	UQuestTriggerComponent* Trigger = NewObject<UQuestTriggerComponent>(Owner);
	Trigger->AddTagsToTrigger(FGameplayTagContainer(TAG_StepGate_Linked));
	Trigger->RegisterComponent();
	Owner->DispatchBeginPlay();
	Trigger->SendTriggerEvent();
	TestEqual(TEXT("fires that reached the running copy's objective"), Running->FiresReceived, 1);
	return true;
}

/**
 * A questline with Resettable Replay on starts over with a clean slate: nothing inside it still answers for the last run before this one gets
 * there. Nested waits for Source, which something outside the questline activates, and Inner was deactivated last time. It is the same when
 * the replay comes after a load. What has Resettable Replay off keeps its answer.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ReplayedQuestlineForgetsItsLastRun,
	"SimpleQuest.StepGate.AReplayedQuestlineForgetsItsLastRun", QuestStepGateTest::Flags)
bool FQuestStepGate_ReplayedQuestlineForgetsItsLastRun::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FGameplayTag PathFacts[2];
	const FScopedFixtureGameplayTags PathTags(UE_PLUGIN_NAME, UE_MODULE_NAME, {
		{ PathFacts[0], TEXT("SimpleQuest.State.StepGateFixture.Path.StepGateFixture.Done") },
		{ PathFacts[1], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Deep.Path.StepGateFixture.Done") } });

	const auto Build = [this](FChapterFixture& F, const bool bSourceForgets)
	{
		if (!F.Build(*this)) return false;
		FAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		FAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Nested);
		FAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FAccess::Prerequisites(F.Nested).AddPathLeaf(TAG_StepGate_Source.GetTagName(), TAG_StepGate_Done.GetTagName(), bSourceForgets);
		FAccess::WireQuestlineExit(F.Gated, TAG_StepGate_Done, TAG_StepGate_Questline);
		FAccess::SetQuestlineResettable(F.Graph.Get());
		for (UQuestStep* Step : { F.Gated, F.Inner, F.Deep }) { FAccess::SetResettable(Step, true); }
		for (UQuest* Quest : { F.Chapter, F.Nested }) { FAccess::SetResettable(Quest, true); }
		FAccess::SetResettable(F.Source, bSourceForgets);
		return true;
	};
	const auto PlayOnce = [this](FChapterFixture& F)
	{
		FAccess::StartQuestline(F.Manager, F.Graph.Get());
		if (!TestFalse(TEXT("first run: Nested started before Source was done"), F.IsLive(TAG_StepGate_Nested))) return false;
		if (!F.StartLive(*this, F.Inner)) return false;
		F.Deactivate(TAG_StepGate_Inner);
		if (!F.StartLive(*this, F.Source) || !F.CompleteObjective(*this, F.Source)) return false;
		if (!TestTrue(TEXT("first run: Nested started once Source was done"), F.IsLive(TAG_StepGate_Nested))) return false;
		if (!F.CompleteObjective(*this, F.Deep) || !F.CompleteObjective(*this, F.Gated)) return false;
		return TestTrue(TEXT("first run: the questline completed"), F.IsCompleted(TAG_StepGate_Questline));
	};

	for (const bool bAfterALoad : { false, true })
	{
		for (const bool bSourceForgets : { true, false })
		{
			const FString Case = FString::Printf(TEXT("%s, Source's Resettable Replay %s: "), bAfterALoad ? TEXT("after a load") : TEXT("same session"),
				bSourceForgets ? TEXT("on") : TEXT("off"));
			FChapterFixture First;
			if (!Build(First, bSourceForgets) || !PlayOnce(First)) return false;

			FChapterFixture Loaded;
			if (bAfterALoad)
			{
				if (!Build(Loaded, bSourceForgets)) return false;
				FSimpleQuestSaveSnapshot Save = USimpleQuestBlueprintLibrary::CaptureQuestState(First.World.GetTestWorld());
				Save.ActiveGraphs.Reset();   // the questline is over, so this game loads it only when it is started again
				USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(Loaded.World.GetTestWorld(), Save, false);
			}
			FChapterFixture& F = bAfterALoad ? Loaded : First;

			FAccess::StartQuestline(F.Manager, F.Graph.Get());
			if (!TestTrue(*(Case + TEXT("Gated runs again")), F.IsLive(TAG_StepGate_Gated))) return false;
			TestEqual(*(Case + TEXT("Nested started on what Source did last time")), F.IsLive(TAG_StepGate_Nested), !bSourceForgets);
			TestFalse(*(Case + TEXT("Inner is still Deactivated from last time")), FQuestLifecycleQuery::IsDeactivated(F.WorldState, TAG_StepGate_Inner));

			if (!F.StartLive(*this, F.Source) || !F.CompleteObjective(*this, F.Source)) return false;
			TestTrue(*(Case + TEXT("Nested runs once Source is done")), F.IsLive(TAG_StepGate_Nested));
		}
	}
	return true;
}

/** The same for a Quest with Resettable Replay on that was deactivated partway through and starts over. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ReplayAfterDeactivation,
	"SimpleQuest.StepGate.AQuestDeactivatedPartwayForgetsItsLastRun", QuestStepGateTest::Flags)
bool FQuestStepGate_ReplayAfterDeactivation::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FGameplayTag PathFact;
	const FScopedFixtureGameplayTags PathTags(UE_PLUGIN_NAME, UE_MODULE_NAME, {
		{ PathFact, TEXT("SimpleQuest.State.StepGateFixture.Chapter.Inner.Path.StepGateFixture.Done") } });

	// Chapter starts Inner, and Deep once Inner is done. Nested comes first, so it asks about Inner before Inner has started over.
	FChapterFixture F;
	if (!F.Build(*this)) return false;
	FAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
	FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
	FAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
	FAccess::Prerequisites(F.Nested).AddPathLeaf(TAG_StepGate_Inner.GetTagName(), TAG_StepGate_Done.GetTagName(), true);
	for (UQuestStep* Step : { F.Inner, F.Deep }) { FAccess::SetResettable(Step, true); }
	for (UQuest* Quest : { F.Chapter, F.Nested }) { FAccess::SetResettable(Quest, true); }
	F.Register();
	F.RequestActivation(TAG_StepGate_Chapter);
	if (!F.CompleteObjective(*this, F.Inner)) return false;
	if (!TestTrue(TEXT("first run: Deep started once Inner was done"), F.IsLive(TAG_StepGate_Deep))) return false;
	F.DeactivateWithInnerGraphs(TAG_StepGate_Chapter);   // Deep is running, and nothing in Chapter is wired to stop it
	if (!TestFalse(TEXT("Chapter is still Live once it is deactivated"), F.IsLive(TAG_StepGate_Chapter))) return false;

	F.RequestActivation(TAG_StepGate_Chapter);
	TestTrue(TEXT("Inner runs again"), F.IsLive(TAG_StepGate_Inner));
	TestFalse(TEXT("Deep started on what Inner did last time"), F.IsLive(TAG_StepGate_Deep));
	TestFalse(TEXT("Deep is still Deactivated from last time"), FQuestLifecycleQuery::IsDeactivated(F.WorldState, TAG_StepGate_Deep));
	if (!F.CompleteObjective(*this, F.Inner)) return false;
	TestTrue(TEXT("Deep runs once Inner is done"), F.IsLive(TAG_StepGate_Deep));
	return true;
}

/** Blocking a Step that is already offered and Enabled publishes DISABLED and keeps the offer. Clearing it publishes ENABLED again. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockingAnOfferDisablesIt,
	"SimpleQuest.StepGate.BlockingAnOfferDisablesIt", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockingAnOfferDisablesIt::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	F.ListenToTheOffer();
	F.Offer(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated reads as Enabled once offered"), F.IsEnabled(TAG_StepGate_Gated))) return false;

	F.Block(TAG_StepGate_Gated);
	TestFalse(TEXT("Gated reads as Enabled while Blocked"), F.IsEnabled(TAG_StepGate_Gated));
	TestTrue(TEXT("Gated still waits for its Giver while Blocked"), F.IsPendingGiver(TAG_StepGate_Gated));

	F.ClearBlock(TAG_StepGate_Gated);
	TestTrue(TEXT("Gated reads as Enabled once the block is cleared"), F.IsEnabled(TAG_StepGate_Gated));
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Activated, Enabled, Blocked, Disabled, Unblocked, Enabled")));
	return true;
}

/** An offer held by both a block and a prerequisite is Enabled only when neither is in the way, whichever clears first. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_EnabledWaitsForBlockAndPrerequisites,
	"SimpleQuest.StepGate.EnabledWaitsForBlockAndPrerequisites", QuestStepGateTest::Flags)
bool FQuestStepGate_EnabledWaitsForBlockAndPrerequisites::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	F.ListenToTheOffer();
	F.Offer(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Gated))) return false;

	F.Block(TAG_StepGate_Gated);
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestFalse(TEXT("prerequisite first: Gated reads as Enabled while still Blocked"), F.IsEnabled(TAG_StepGate_Gated));
	F.ClearBlock(TAG_StepGate_Gated);
	TestTrue(TEXT("prerequisite first: Gated reads as Enabled once the block is cleared"), F.IsEnabled(TAG_StepGate_Gated));

	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	F.Block(TAG_StepGate_Gated);
	F.ClearBlock(TAG_StepGate_Gated);
	TestFalse(TEXT("block first: Gated reads as Enabled with its prerequisite unmet"), F.IsEnabled(TAG_StepGate_Gated));
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestTrue(TEXT("block first: Gated reads as Enabled once its prerequisite is met"), F.IsEnabled(TAG_StepGate_Gated));

	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Activated, Blocked, Unblocked, Enabled, Disabled, Blocked, Unblocked, Enabled")));
	return true;
}

/** A subscriber can answer ACTIVATED on the spot. ENABLED goes by where that leaves the offer, not by how things stood before it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_AnswerInsideActivated,
	"SimpleQuest.StepGate.AnswerInsideActivated", QuestStepGateTest::Flags)
bool FQuestStepGate_AnswerInsideActivated::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.ListenToTheOffer();
		F.Listener->AnswerActivated = [&F]() { F.Block(TAG_StepGate_Gated); };
		F.Offer(TAG_StepGate_Gated);
		if (!TestTrue(TEXT("blocked on ACTIVATED: Gated is Blocked"), F.IsBlocked(TAG_StepGate_Gated))) return false;
		F.ClearBlock(TAG_StepGate_Gated);
		TestEqual(TEXT("blocked on ACTIVATED: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Activated, Blocked, Unblocked, Enabled")));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.ListenToTheOffer();
		F.Listener->AnswerActivated = [&F]() { F.Give(TAG_StepGate_Gated); };
		F.Offer(TAG_StepGate_Gated);
		if (!TestTrue(TEXT("given on ACTIVATED: Gated went Live"), F.IsLive(TAG_StepGate_Gated))) return false;
		TestEqual(TEXT("given on ACTIVATED: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Activated, Started")));
	}
	return true;
}

/**
 * A save keeps an offered Step's facts, not what the offer is waiting on, so restoring its questline has to work that out again.
 * Each case is set up as a load leaves things: the facts are already in world state when the questline is restored.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_OfferSurvivesALoad,
	"SimpleQuest.StepGate.OfferSurvivesALoad", QuestStepGateTest::Flags)
bool FQuestStepGate_OfferSurvivesALoad::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.WorldState->AddFact(FQuestTagComposer::ResolveStateFactTag(TAG_StepGate_Gated, EQuestStateLeaf::PendingGiver));
		F.WorldState->AddFact(FQuestTagComposer::ResolveStateFactTag(TAG_StepGate_Gated, EQuestStateLeaf::Blocked));
		F.Restore();
		F.ListenToTheOffer();
		F.ClearBlock(TAG_StepGate_Gated);
		TestEqual(TEXT("saved while Blocked: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Unblocked, Enabled")));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.WorldState->AddFact(FQuestTagComposer::ResolveStateFactTag(TAG_StepGate_Gated, EQuestStateLeaf::PendingGiver));
		F.Restore();
		F.ListenToTheOffer();
		if (!TestFalse(TEXT("saved with a prerequisite unmet: Gated reads as Enabled"), F.IsEnabled(TAG_StepGate_Gated))) return false;

		AddExpectedMessagePlain(TEXT("refused - "), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		F.Give(TAG_StepGate_Gated);
		TestEqual(TEXT("saved with a prerequisite unmet: Give Blocked events naming it"),
			F.Listener->GiveRefusalsFor(EQuestActivationBlocker::PrereqUnmet), 1);

		// No ACTIVATED in the sequence: the offer was announced before the save, and giving it doesn't announce it again.
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		F.Give(TAG_StepGate_Gated);
		TestTrue(TEXT("saved with a prerequisite unmet: Gated went Live when given once it was met"), F.IsLive(TAG_StepGate_Gated));
		TestEqual(TEXT("saved with a prerequisite unmet: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("GiveBlocked, Enabled, Started")));
	}
	return true;
}

/**
 * ACTIVATED tells subscribers where a Step's prerequisites stand, and a Step with no Giver starts whatever they say. One that
 * starts with a prerequisite unmet has to say so, to whoever hears it live and to whoever subscribes later.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ActivatedCarriesTheRealStatus,
	"SimpleQuest.StepGate.ActivatedCarriesTheRealPrerequisiteStatus", QuestStepGateTest::Flags)
bool FQuestStepGate_ActivatedCarriesTheRealStatus::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	F.ListenToTheOffer();
	if (!F.StartLive(*this, F.Gated)) return false;

	if (!TestEqual(TEXT("ACTIVATED events for Gated"), F.Listener->ActivatedStatuses.Num(), 1)) return false;
	const FQuestPrereqStatus& Heard = F.Listener->ActivatedStatuses[0];
	TestFalse(TEXT("ACTIVATED said Gated's prerequisites were met while the door was closed"), Heard.bSatisfied);
	const bool bListsTheDoor = Heard.Leaves.ContainsByPredicate([](const FQuestPrereqLeafStatus& Leaf)
	{
		return Leaf.LeafTag == TAG_StepGate_DoorOpen && !Leaf.bSatisfied;
	});
	TestTrue(TEXT("ACTIVATED listed the closed door as unmet"), bListsTheDoor);

	const FQuestCatchUpFanout::FTagReconstruction Late =
		FQuestCatchUpFanout::ReconstructTag(TAG_StepGate_Gated, TAG_StepGate_Gated, F.WorldState, F.QuestState);
	TestFalse(TEXT("ACTIVATED replayed to a late subscriber said Gated's prerequisites were met"), Late.PrereqStatus.bSatisfied);
	return true;
}

/** A running Step tells its subscribers each time its prerequisites are met or stop being met, whichever setting they gate. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_LiveStepReportsPrerequisiteFlips,
	"SimpleQuest.StepGate.LiveStepReportsPrerequisiteFlips", QuestStepGateTest::Flags)
bool FQuestStepGate_LiveStepReportsPrerequisiteFlips::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const EPrerequisiteGateMode Mode : { EPrerequisiteGateMode::GatesProgression, EPrerequisiteGateMode::GatesCompletion })
	{
		const FString Setting = StaticEnum<EPrerequisiteGateMode>()->GetNameStringByValue(static_cast<int64>(Mode));

		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::SetGateMode(F.Gated, Mode);
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		F.ListenToTheOffer();
		F.ListenToPrerequisites();
		if (!F.StartLive(*this, F.Gated)) return false;

		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
		TestEqual(*FString::Printf(TEXT("%s: the events Gated's subscribers heard, in order"), *Setting), F.Listener->SequenceText(),
			FString(TEXT("Activated, Started, PrereqsMet, PrereqsUnmet")));
	}
	return true;
}

/** The event is about the whole answer. With two prerequisites that must both be met, the first one says nothing. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_OnePrerequisiteOfTwoIsNotAFlip,
	"SimpleQuest.StepGate.OnePrerequisiteOfTwoIsNotAFlip", QuestStepGateTest::Flags)
bool FQuestStepGate_OnePrerequisiteOfTwoIsNotAFlip::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FPrerequisiteExpression& Prerequisites = FQuestStepGateTestAccess::Prerequisites(F.Gated);
	const int32 AndIndex = Prerequisites.AddCombinator(EPrerequisiteExpressionType::And);
	Prerequisites.AddCombinatorChild(AndIndex, Prerequisites.AddFactLeaf(TAG_StepGate_DoorOpen));
	Prerequisites.AddCombinatorChild(AndIndex, Prerequisites.AddPathLeaf(TAG_StepGate_Source.GetTagName(), TAG_StepGate_Done.GetTagName()));
	Prerequisites.RootIndex = AndIndex;
	F.Register();
	F.ListenToPrerequisites();
	if (!F.StartLive(*this, F.Gated) || !F.StartLive(*this, F.Source)) return false;

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("events Gated's subscribers heard with only the door open"), F.Listener->Sequence.Num(), 0);
	if (!F.CompleteObjective(*this, F.Source)) return false;
	TestEqual(TEXT("the events Gated's subscribers heard once both were met"), F.Listener->SequenceText(), FString(TEXT("PrereqsMet")));
	return true;
}

/**
 * While a Step waits for its Giver, the flip comes first and ENABLED or DISABLED follows, if it follows at all. A block changes
 * whether the Step can be given, not whether its prerequisites are met, so it never publishes a flip.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_OfferReportsFlipsBeforeEnabled,
	"SimpleQuest.StepGate.OfferReportsFlipsBeforeEnabledAndDisabled", QuestStepGateTest::Flags)
bool FQuestStepGate_OfferReportsFlipsBeforeEnabled::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	F.ListenToTheOffer();
	F.ListenToPrerequisites();
	F.Offer(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Gated))) return false;

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	F.Block(TAG_StepGate_Gated);
	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);   // already not Enabled, so only the flip is news
	F.ClearBlock(TAG_StepGate_Gated);                  // and still not Enabled, with the door closed
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Activated, PrereqsMet, Enabled, Blocked, Disabled, PrereqsUnmet, Unblocked, PrereqsMet, Enabled, PrereqsUnmet, Disabled")));
	return true;
}

/** A given Step keeps reporting after the give. ENABLED and DISABLED don't come back with it: there is nothing left to give. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_GivenStepKeepsReportingFlips,
	"SimpleQuest.StepGate.GivenStepKeepsReportingFlips", QuestStepGateTest::Flags)
bool FQuestStepGate_GivenStepKeepsReportingFlips::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	F.ListenToTheOffer();
	F.ListenToPrerequisites();
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);   // met, so the give is accepted
	if (!F.StartGiven(*this, F.Gated)) return false;

	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Activated, Enabled, Started, PrereqsUnmet, PrereqsMet")));
	return true;
}

/** When a flip releases a completion the Step was holding, subscribers hear the reason before the result. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_FlipComesBeforeTheCompletionItReleases,
	"SimpleQuest.StepGate.FlipComesBeforeTheCompletionItReleases", QuestStepGateTest::Flags)
bool FQuestStepGate_FlipComesBeforeTheCompletionItReleases::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	F.ListenToPrerequisites();
	if (!F.StartLive(*this, F.Gated) || !F.CompleteObjective(*this, F.Gated)) return false;
	if (!TestTrue(TEXT("the manager holds Gated's completion"), F.IsHolding(TAG_StepGate_Gated))) return false;

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(), FString(TEXT("PrereqsMet, Ended")));
	return true;
}

/** Once a Step ends, by completing or by being deactivated, its prerequisites are nobody's news and nothing is kept about them. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_EndedStepStopsReportingFlips,
	"SimpleQuest.StepGate.EndedStepStopsReportingFlips", QuestStepGateTest::Flags)
bool FQuestStepGate_EndedStepStopsReportingFlips::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	// Both ways of ending start the same: a running Step whose door has just opened, which is the one flip it should report.
	const auto StartAndOpenTheDoor = [this](FFixture& F) -> bool
	{
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		F.ListenToPrerequisites();
		if (!F.StartLive(*this, F.Gated)) return false;
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		return true;
	};
	const auto CloseAndOpenTheDoor = [](FFixture& F)
	{
		F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	};

	{
		FFixture F;
		if (!StartAndOpenTheDoor(F) || !F.CompleteObjective(*this, F.Gated)) return false;
		if (!TestTrue(TEXT("completed: Gated completed"), F.IsCompleted(TAG_StepGate_Gated))) return false;
		TestFalse(TEXT("completed: quest state still keeps a prerequisite status for Gated"),
			F.QuestState->GetAllCachedPrereqStatus().Contains(TAG_StepGate_Gated));
		CloseAndOpenTheDoor(F);
		TestEqual(TEXT("completed: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(), FString(TEXT("PrereqsMet, Ended")));
	}
	{
		FFixture F;
		if (!StartAndOpenTheDoor(F)) return false;
		F.Deactivate(TAG_StepGate_Gated);
		if (!TestFalse(TEXT("deactivated: Gated is Live"), F.IsLive(TAG_StepGate_Gated))) return false;
		TestFalse(TEXT("deactivated: quest state still keeps a prerequisite status for Gated"),
			F.QuestState->GetAllCachedPrereqStatus().Contains(TAG_StepGate_Gated));
		CloseAndOpenTheDoor(F);
		TestEqual(TEXT("deactivated: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(), FString(TEXT("PrereqsMet")));
	}
	return true;
}

/**
 * A subscriber can meet the prerequisites from inside ACTIVATED, which has just told everyone they're unmet. The flip still
 * goes out, after ACTIVATED, or everyone who believed it would be left wrong.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_FlipInsideActivatedIsReported,
	"SimpleQuest.StepGate.FlipInsideActivatedIsReported", QuestStepGateTest::Flags)
bool FQuestStepGate_FlipInsideActivatedIsReported::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		F.ListenToTheOffer();
		F.ListenToPrerequisites();
		F.Listener->AnswerActivated = [&F]() { F.WorldState->AddFact(TAG_StepGate_DoorOpen); };
		if (!F.StartLive(*this, F.Gated)) return false;
		TestEqual(TEXT("with no Giver: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Activated, PrereqsMet, Started")));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		F.ListenToTheOffer();
		F.ListenToPrerequisites();
		F.Listener->AnswerActivated = [&F]() { F.WorldState->AddFact(TAG_StepGate_DoorOpen); };
		F.Offer(TAG_StepGate_Gated);
		TestEqual(TEXT("with a Giver: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Activated, PrereqsMet, Enabled")));
	}
	return true;
}

/**
 * A save keeps a running Step's facts, not where its prerequisites stood, so restoring its questline has to work that out again
 * and go on reporting. Set up as a load leaves things: the facts are already in world state when the questline is restored.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_LiveStepReportsFlipsAfterALoad,
	"SimpleQuest.StepGate.LiveStepReportsFlipsAfterALoad", QuestStepGateTest::Flags)
bool FQuestStepGate_LiveStepReportsFlipsAfterALoad::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.WorldState->AddFact(FQuestTagComposer::ResolveStateFactTag(TAG_StepGate_Gated, EQuestStateLeaf::Started));
	F.WorldState->AddFact(FQuestTagComposer::ResolveStateFactTag(TAG_StepGate_Gated, EQuestStateLeaf::Live));
	F.Restore();
	F.ListenToTheOffer();
	F.ListenToPrerequisites();
	if (!TestNotNull(TEXT("Gated's live test objective after the restore"), F.ObjectiveOf(F.Gated))) return false;
	TestFalse(TEXT("quest state says Gated's prerequisites are met after the restore"),
		F.QuestState->GetQuestPrereqStatus(TAG_StepGate_Gated).bSatisfied);

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(), FString(TEXT("PrereqsMet, PrereqsUnmet")));
	return true;
}

/**
 * Resolve Quest completes a running Step the way its own objective would. The outcome is recorded on its path, which is where a
 * wired prerequisite looks for it, and whatever that outcome is wired to starts.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestRunsTheGraph,
	"SimpleQuest.StepGate.ResolveQuestRunsTheGraph", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestRunsTheGraph::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Source);
	F.Register();
	if (!F.StartLive(*this, F.Gated)) return false;

	F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
	TestTrue(TEXT("Gated completed when resolved"), F.IsCompleted(TAG_StepGate_Gated));
	TestEqual(TEXT("COMPLETED events for Gated"), F.Listener->Count(TEXT("Ended")), 1);
	TestTrue(TEXT("quest state has Gated's completion on its outcome's path"),
		F.QuestState->HasResolvedAtPath(TAG_StepGate_Gated, TAG_StepGate_Done.GetTagName()));
	TestTrue(TEXT("Source, which that outcome is wired to, went Live"), F.IsLive(TAG_StepGate_Source));
	return true;
}

/**
 * The objective of a resolved Step is told it was interrupted, and let go. Left bound to the Step, one that listens to the game
 * directly could complete the Step a second time.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestStopsTheObjective,
	"SimpleQuest.StepGate.ResolveQuestStopsTheObjective", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestStopsTheObjective::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	if (!F.StartLive(*this, F.Gated)) return false;
	UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
	if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;

	F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
	TestEqual(TEXT("times Gated's objective was told it was interrupted"), Objective->Interruptions, 1);
	TestNull(TEXT("Gated's live objective after Gated was resolved"), F.LiveObjective(F.Gated));

	// The objective warns each time it tells a framework that has stopped listening: once for the completion, and once for each
	// of the four reports below.
	AddExpectedMessagePlain(TEXT("was released by its owning Step"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 5);
	Objective->CompleteNow(TAG_StepGate_Done);
	TestEqual(TEXT("COMPLETED events for Gated after its old objective tried to complete it too"), F.Listener->Count(TEXT("Ended")), 1);

	// Nothing else it reports is heard either.
	using FHears = UQuestStepGateTestListener;
	F.Signals->SubscribeMessage<FQuestProgressEvent>(TAG_StepGate_Gated, F.Listener.Get(), &FHears::OnProgress);
	F.Signals->SubscribeMessage<FQuestTriggerResponseEvent>(TAG_StepGate_Gated, F.Listener.Get(), &FHears::OnTriggerResponded);
	F.Signals->SubscribeMessage<FQuestTriggerDeactivatedEvent>(TAG_StepGate_Gated, F.Listener.Get(), &FHears::OnTriggerDeactivated);
	F.Signals->SubscribeMessage<FQuestTriggerSatisfiedEvent>(TAG_StepGate_Gated, F.Listener.Get(), &FHears::OnTriggerSatisfied);
	Objective->ReportNow();
	Objective->RefuseTriggerNow();
	Objective->EndTriggerNow();
	Objective->CountTriggerNow();
	const TCHAR* Reports[] = { TEXT("Progress"), TEXT("TriggerResponded"), TEXT("TriggerRefused"), TEXT("TriggerDeactivated"), TEXT("TriggerSatisfied") };
	for (const TCHAR* Report : Reports)
	{
		TestEqual(*FString::Printf(TEXT("times %s was heard from the objective Gated had let go of"), Report), F.Listener->Count(Report), 0);
	}
	return true;
}

/**
 * An objective that is told it was interrupted can act on the quest from its own cleanup. If it ends its Step, Resolve Quest has
 * nothing left to complete, now or once the prerequisites are met. If it meets the prerequisites, the completion goes through
 * straight away. If it completes the Step itself while the call is forcing it, the Step still completes once, with the outcome the
 * call named.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestAllowsForTheObjectivesCleanup,
	"SimpleQuest.StepGate.ResolveQuestAllowsForTheObjectivesCleanup", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestAllowsForTheObjectivesCleanup::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		if (!F.StartLive(*this, F.Gated)) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
		if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;
		Objective->WhenInterrupted = [&F]() { F.Deactivate(TAG_StepGate_Gated); };

		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		TestEqual(TEXT("ends its Step: times the objective was told it was interrupted"), Objective->Interruptions, 1);
		TestFalse(TEXT("ends its Step: Gated is Live"), F.IsLive(TAG_StepGate_Gated));
		TestFalse(TEXT("ends its Step: Gated completed"), F.IsCompleted(TAG_StepGate_Gated));
		TestEqual(TEXT("ends its Step: COMPLETED events for Gated"), F.Listener->Count(TEXT("Ended")), 0);
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		if (!F.StartLive(*this, F.Gated)) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
		if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;
		Objective->WhenInterrupted = [&F]() { F.Deactivate(TAG_StepGate_Gated); };

		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		TestEqual(TEXT("ends its Step, door closed: times the objective was told it was interrupted"), Objective->Interruptions, 1);
		TestFalse(TEXT("ends its Step, door closed: the manager holds a completion for Gated"), F.IsHolding(TAG_StepGate_Gated));

		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestFalse(TEXT("ends its Step, door closed: Gated completed once the door opened"), F.IsCompleted(TAG_StepGate_Gated));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		if (!F.StartLive(*this, F.Gated)) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
		if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;
		Objective->WhenInterrupted = [&F]() { F.WorldState->AddFact(TAG_StepGate_DoorOpen); };

		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		TestTrue(TEXT("meets the prerequisite: Gated completed"), F.IsCompleted(TAG_StepGate_Gated));
		TestFalse(TEXT("meets the prerequisite: the manager still holds Gated's completion"), F.IsHolding(TAG_StepGate_Gated));
		TestEqual(TEXT("meets the prerequisite: COMPLETED events for Gated"), F.Listener->Count(TEXT("Ended")), 1);
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		if (!F.StartLive(*this, F.Gated)) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
		if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;
		Objective->WhenInterrupted = [Objective]() { Objective->CompleteNow(TAG_StepGate_Other); };

		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done, true);
		TestTrue(TEXT("completes itself: the objective's own completion was accepted"), Objective->HasCompleted());
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);   // would let a completion that was still held go through
		if (TestEqual(TEXT("completes itself: COMPLETED events for Gated"), F.Listener->Completions.Num(), 1))
		{
			TestTrue(TEXT("completes itself: Gated completed with the outcome Resolve Quest named"),
				F.Listener->Completions[0].OutcomeTag == TAG_StepGate_Done);
		}
	}
	return true;
}

/**
 * Resolve Quest waits for unmet prerequisites, as an objective's own completion does, and goes through the moment they're met.
 * Force Forward Activation skips the wait. If the objective's own completion is already waiting, the call takes its place.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestWaitsForPrerequisites,
	"SimpleQuest.StepGate.ResolveQuestWaitsForPrerequisitesUnlessForced", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestWaitsForPrerequisites::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	// Every case starts the same: Gated runs behind a closed door, and its outcome is wired to start Source.
	const auto StartBehindAClosedDoor = [this](FFixture& F) -> bool
	{
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Source);
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		return F.StartLive(*this, F.Gated) && TestNotNull(TEXT("Gated's live test objective"), F.ObjectiveOf(F.Gated));
	};

	{
		FFixture F;
		if (!StartBehindAClosedDoor(F)) return false;
		const UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);

		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		TestFalse(TEXT("waiting: Gated completed while its prerequisite was unmet"), F.IsCompleted(TAG_StepGate_Gated));
		TestTrue(TEXT("waiting: the manager holds Gated's completion"), F.IsHolding(TAG_StepGate_Gated));
		TestEqual(TEXT("waiting: times Gated's objective was told it was interrupted"), Objective->Interruptions, 1);

		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestTrue(TEXT("waiting: Gated completed once its prerequisite was met"), F.IsCompleted(TAG_StepGate_Gated));
		TestEqual(TEXT("waiting: COMPLETED events for Gated"), F.Listener->Count(TEXT("Ended")), 1);
		TestTrue(TEXT("waiting: Source went Live once Gated completed"), F.IsLive(TAG_StepGate_Source));
	}
	{
		FFixture F;
		if (!StartBehindAClosedDoor(F)) return false;

		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done, true);
		TestTrue(TEXT("forced: Gated completed while its prerequisite was unmet"), F.IsCompleted(TAG_StepGate_Gated));
		TestFalse(TEXT("forced: the manager holds Gated's completion"), F.IsHolding(TAG_StepGate_Gated));
		TestTrue(TEXT("forced: Source went Live"), F.IsLive(TAG_StepGate_Source));
	}
	{
		FFixture F;
		if (!StartBehindAClosedDoor(F)) return false;

		F.ObjectiveOf(F.Gated)->CompleteNow(TAG_StepGate_Other);
		if (!TestTrue(TEXT("replacing: the manager holds the objective's own completion"), F.IsHolding(TAG_StepGate_Gated))) return false;
		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		TestFalse(TEXT("replacing: Gated completed while its prerequisite was unmet"), F.IsCompleted(TAG_StepGate_Gated));

		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		if (TestEqual(TEXT("replacing: COMPLETED events for Gated"), F.Listener->Completions.Num(), 1))
		{
			TestTrue(TEXT("replacing: Gated completed with the outcome Resolve Quest named"),
				F.Listener->Completions[0].OutcomeTag == TAG_StepGate_Done);
		}
	}
	return true;
}

/**
 * Block refuses Resolve Quest, with or without Force Forward Activation. Nothing is kept, so clearing the block completes
 * nothing, and a running Step's objective is still there to finish. An offered Step goes on waiting for its Giver.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockRefusesResolveQuest,
	"SimpleQuest.StepGate.BlockRefusesResolveQuest", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockRefusesResolveQuest::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	AddExpectedMessagePlain(TEXT("refused - it is Blocked"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);

	for (const bool bForce : { false, true })
	{
		const TCHAR* Which = bForce ? TEXT("running, forced") : TEXT("running, not forced");
		const auto Label = [Which](const TCHAR* Claim) { return FString::Printf(TEXT("%s: %s"), Which, Claim); };

		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		if (!F.StartLive(*this, F.Gated)) return false;
		F.Block(TAG_StepGate_Gated);

		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done, bForce);
		TestEqual(*Label(TEXT("PROGRESS REFUSED events for Gated naming the block")), F.Listener->RefusalsFor(EQuestActivationBlocker::Blocked), 1);
		if (!TestFalse(*Label(TEXT("Gated completed while Blocked")), F.IsCompleted(TAG_StepGate_Gated))) continue;   // nothing left to ask
		TestNotNull(*Label(TEXT("Gated's live objective after the refusal")), F.LiveObjective(F.Gated));

		F.ClearBlock(TAG_StepGate_Gated);
		TestFalse(*Label(TEXT("clearing the block replayed the refused call")), F.IsCompleted(TAG_StepGate_Gated));
		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done, bForce);
		TestTrue(*Label(TEXT("Gated completed when resolved after the clear")), F.IsCompleted(TAG_StepGate_Gated));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.Offer(TAG_StepGate_Gated);
		if (!TestTrue(TEXT("offered: Gated waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Gated))) return false;
		F.Block(TAG_StepGate_Gated);

		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		TestFalse(TEXT("offered: Gated completed while Blocked"), F.IsCompleted(TAG_StepGate_Gated));
		TestTrue(TEXT("offered: Gated still waits for its Giver after the refusal"), F.IsPendingGiver(TAG_StepGate_Gated));
	}
	return true;
}

/**
 * Resolve Quest completes a Step nobody has given yet, and it never starts. Prerequisites hold it as they do a running Step. When
 * the offered Step was the only thing active, its questline stops being Live.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestCompletesAnOfferedStep,
	"SimpleQuest.StepGate.ResolveQuestCompletesAnOfferedStep", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestCompletesAnOfferedStep::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Source);
		F.Register();
		F.ListenToTheOffer();
		F.Offer(TAG_StepGate_Gated);
		if (!TestTrue(TEXT("wired: Gated waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Gated))) return false;

		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		TestTrue(TEXT("wired: Gated completed when resolved"), F.IsCompleted(TAG_StepGate_Gated));
		TestFalse(TEXT("wired: Gated still waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Gated));
		TestEqual(TEXT("wired: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Activated, Enabled, Ended")));
		TestTrue(TEXT("wired: Source went Live"), F.IsLive(TAG_StepGate_Source));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.Offer(TAG_StepGate_Gated);
		if (!TestTrue(TEXT("alone: the questline is Live while Gated is offered"), F.IsLive(TAG_StepGate_Questline))) return false;

		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		TestFalse(TEXT("alone: the questline is Live after Gated completed"), F.IsLive(TAG_StepGate_Questline));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		F.ListenToTheOffer();
		F.Offer(TAG_StepGate_Gated);
		if (!TestTrue(TEXT("waiting: Gated waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Gated))) return false;

		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		TestFalse(TEXT("waiting: Gated completed while its prerequisite was unmet"), F.IsCompleted(TAG_StepGate_Gated));
		TestTrue(TEXT("waiting: Gated is still offered while its completion waits"), F.IsPendingGiver(TAG_StepGate_Gated));

		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestTrue(TEXT("waiting: Gated completed once its prerequisite was met"), F.IsCompleted(TAG_StepGate_Gated));
		TestEqual(TEXT("waiting: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Activated, Enabled, Ended")));
	}
	return true;
}

/** Deactivating an offered Step ends everything about it: its questline stops being Live, and a completion it was holding is dropped. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_DeactivatingAnOfferedStepEndsIt,
	"SimpleQuest.StepGate.DeactivatingAnOfferedStepEndsIt", QuestStepGateTest::Flags)
bool FQuestStepGate_DeactivatingAnOfferedStepEndsIt::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.Offer(TAG_StepGate_Gated);
		if (!TestTrue(TEXT("the questline is Live while Gated is offered"), F.IsLive(TAG_StepGate_Questline))) return false;

		F.Deactivate(TAG_StepGate_Gated);
		TestFalse(TEXT("the questline is Live after Gated was deactivated"), F.IsLive(TAG_StepGate_Questline));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		F.Offer(TAG_StepGate_Gated);
		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		if (!TestTrue(TEXT("the manager holds Gated's completion"), F.IsHolding(TAG_StepGate_Gated))) return false;

		F.Deactivate(TAG_StepGate_Gated);
		TestFalse(TEXT("the manager still holds Gated's completion after Gated was deactivated"), F.IsHolding(TAG_StepGate_Gated));
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestFalse(TEXT("Gated completed after it was deactivated"), F.IsCompleted(TAG_StepGate_Gated));
	}
	return true;
}

/**
 * COMPLETED, and whatever the outcome starts, get what the caller of Resolve Quest passed. They never get what an earlier
 * completion of the same Step passed.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestPassesItsCallersDetails,
	"SimpleQuest.StepGate.ResolveQuestPassesItsCallersDetails", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestPassesItsCallersDetails::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Source);
		F.Register();
		if (!F.StartLive(*this, F.Gated)) return false;

		FQuestEventPayload Details;
		Details.CustomTag = TAG_StepGate_Other;
		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done, false, Details);
		if (!TestEqual(TEXT("first: COMPLETED events for Gated"), F.Listener->Completions.Num(), 1)) return false;
		TestTrue(TEXT("first: COMPLETED carries the caller's custom tag"), F.Listener->Completions[0].Payload.CustomTag == TAG_StepGate_Other);
		TestTrue(TEXT("first: COMPLETED says it came from outside the graph"),
			F.Listener->Completions[0].Source == EQuestResolutionSource::External);
		TestTrue(TEXT("first: Source was started with the caller's custom tag"),
			F.Received(F.Source).IncomingParams.CustomTag == TAG_StepGate_Other);
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Source);
		F.Register();
		if (!F.StartLive(*this, F.Gated)) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
		if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;

		FQuestObjectiveTriggerContext EarlierDetails;
		EarlierDetails.CustomTag = TAG_StepGate_Other;
		Objective->CompleteNow(TAG_StepGate_Done, EarlierDetails);
		F.Deactivate(TAG_StepGate_Source);   // so the second completion has something to start
		if (!F.StartLive(*this, F.Gated)) return false;

		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		if (!TestEqual(TEXT("second: COMPLETED events for Gated"), F.Listener->Completions.Num(), 2)) return false;
		TestFalse(TEXT("second: COMPLETED carries the earlier completion's custom tag"), F.Listener->Completions[1].Payload.CustomTag.IsValid());
		TestTrue(TEXT("second: Source went Live again"), F.IsLive(TAG_StepGate_Source));
		TestFalse(TEXT("second: Source was started with the earlier completion's custom tag"),
			F.Received(F.Source).IncomingParams.CustomTag.IsValid());
	}
	return true;
}

/**
 * Resolving a running Quest first ends everything active inside it, innermost first. Each of those publishes DEACTIVATED, but nothing
 * wired to their Deactivated outputs starts. Then the Quest completes, once, and whatever the outcome is wired to starts, with
 * what the caller passed.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestEndsWhatRunsInside,
	"SimpleQuest.StepGate.ResolveQuestEndsWhatRunsInsideAQuest", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestEndsWhatRunsInside::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireDeactivated(F.Inner, TAG_StepGate_Gated);
		FQuestStepGateTestAccess::WireOutcome(F.Chapter, TAG_StepGate_Done, TAG_StepGate_Source);
		F.Register();
		F.ListenByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested, TAG_StepGate_Deep });
		F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Deep));
		if (!F.StartLive(*this, F.Chapter)) return false;
		if (!TestTrue(TEXT("Deep waits for its Giver once Chapter starts"), F.IsPendingGiver(TAG_StepGate_Deep))) return false;
		const UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Inner);
		if (!TestNotNull(TEXT("Inner's live test objective"), Objective)) return false;

		FQuestEventPayload Details;
		Details.CustomTag = TAG_StepGate_Other;
		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done, false, Details);
		TestEqual(TEXT("times Inner's objective was told it was interrupted"), Objective->Interruptions, 1);
		TestFalse(TEXT("Inner is Live after Chapter was resolved"), F.IsLive(TAG_StepGate_Inner));
		TestFalse(TEXT("Deep still waits for its Giver after Chapter was resolved"), F.IsPendingGiver(TAG_StepGate_Deep));
		TestEqual(TEXT("DEACTIVATED events for Inner"), F.Listener->Count(TEXT("Inner Deactivated")), 1);
		TestEqual(TEXT("DEACTIVATED events for Deep"), F.Listener->Count(TEXT("Deep Deactivated")), 1);
		TestTrue(TEXT("Nested's DEACTIVATED and then Chapter's COMPLETED come after everything else"),
			F.Listener->SequenceText().EndsWith(TEXT("Nested Deactivated, Chapter Ended")));
		TestFalse(TEXT("Gated, which Inner's Deactivated output is wired to, went Live"), F.IsLive(TAG_StepGate_Gated));
		TestFalse(TEXT("Chapter is Live after it was resolved"), F.IsLive(TAG_StepGate_Chapter));
		TestTrue(TEXT("Source, which the outcome is wired to, went Live"), F.IsLive(TAG_StepGate_Source));
		TestTrue(TEXT("Source was started with the caller's custom tag"),
			F.Received(F.Source).IncomingParams.CustomTag == TAG_StepGate_Other);
		if (TestEqual(TEXT("COMPLETED events for Chapter"), F.Listener->Completions.Num(), 1))
		{
			TestTrue(TEXT("COMPLETED carries the caller's custom tag"), F.Listener->Completions[0].Payload.CustomTag == TAG_StepGate_Other);
			TestTrue(TEXT("COMPLETED says it came from outside the graph"),
				F.Listener->Completions[0].Source == EQuestResolutionSource::External);
		}
	}
	{
		// Shows the wire above works, so Gated staying down there means something.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::WireDeactivated(F.Inner, TAG_StepGate_Gated);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;

		F.Deactivate(TAG_StepGate_Inner);
		TestTrue(TEXT("Gated went Live when Inner itself was deactivated"), F.IsLive(TAG_StepGate_Gated));
	}
	return true;
}

/**
 * A Quest that has started is active even while nothing inside it is, as when its only content waits on a prerequisite. Resolve
 * Quest completes it all the same, and what was waiting never starts.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestEndsWhatWaitsInside,
	"SimpleQuest.StepGate.ResolveQuestEndsWhatWaitsInsideAQuest", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestEndsWhatWaitsInside::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FChapterFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
	FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
	FQuestStepGateTestAccess::Prerequisites(F.Nested).AddFactLeaf(TAG_StepGate_DoorOpen);
	FQuestStepGateTestAccess::WireOutcome(F.Chapter, TAG_StepGate_Done, TAG_StepGate_Source);
	F.Register();
	F.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Chapter started"), FQuestLifecycleQuery::IsStarted(F.WorldState, TAG_StepGate_Chapter))) return false;
	if (!TestFalse(TEXT("Chapter is Live with nothing inside it active"), F.IsLive(TAG_StepGate_Chapter))) return false;
	if (!TestTrue(TEXT("Nested waits for its prerequisite"), F.IsWaiting(F.Nested))) return false;

	F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done);
	TestTrue(TEXT("Chapter completed when resolved"), F.IsCompleted(TAG_StepGate_Chapter));
	TestTrue(TEXT("Source went Live"), F.IsLive(TAG_StepGate_Source));
	TestFalse(TEXT("Nested still waits for its prerequisite after Chapter was resolved"), F.IsWaiting(F.Nested));

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestFalse(TEXT("Deep went Live once Nested's prerequisite was met"), F.IsLive(TAG_StepGate_Deep));
	return true;
}

/**
 * A Quest nobody has given yet waits for its prerequisites, unless the call is forced, and never starts. Once a Quest is running its
 * prerequisites have done their job, so one that stops being met holds nothing up.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestWaitsForAnOfferedQuest,
	"SimpleQuest.StepGate.ResolveQuestWaitsForAnOfferedQuestsPrerequisites", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestWaitsForAnOfferedQuest::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	// Every case has the same Quest: Chapter starts Inner, its outcome is wired to start Source, and it needs the door open.
	const auto BuildBehindADoor = [this](FChapterFixture& F) -> bool
	{
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::WireOutcome(F.Chapter, TAG_StepGate_Done, TAG_StepGate_Source);
		FQuestStepGateTestAccess::Prerequisites(F.Chapter).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		F.ListenByName({ TAG_StepGate_Chapter });
		return true;
	};

	{
		FChapterFixture F;
		if (!BuildBehindADoor(F)) return false;
		F.Offer(TAG_StepGate_Chapter);
		if (!TestTrue(TEXT("waiting: Chapter waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Chapter))) return false;

		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done);
		TestFalse(TEXT("waiting: Chapter completed while its prerequisite was unmet"), F.IsCompleted(TAG_StepGate_Chapter));
		TestTrue(TEXT("waiting: Chapter is still offered while its completion waits"), F.IsPendingGiver(TAG_StepGate_Chapter));

		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestEqual(TEXT("waiting: COMPLETED events for Chapter once its prerequisite was met"), F.Listener->Count(TEXT("Chapter Ended")), 1);
		TestTrue(TEXT("waiting: Source went Live once Chapter completed"), F.IsLive(TAG_StepGate_Source));
		TestFalse(TEXT("waiting: Chapter ever started"), FQuestLifecycleQuery::IsStarted(F.WorldState, TAG_StepGate_Chapter));
	}
	{
		FChapterFixture F;
		if (!BuildBehindADoor(F)) return false;
		F.Offer(TAG_StepGate_Chapter);
		if (!TestTrue(TEXT("forced: Chapter waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Chapter))) return false;

		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done, true);
		TestTrue(TEXT("forced: Chapter completed while its prerequisite was unmet"), F.IsCompleted(TAG_StepGate_Chapter));
		TestTrue(TEXT("forced: Source went Live"), F.IsLive(TAG_StepGate_Source));
	}
	{
		FChapterFixture F;
		if (!BuildBehindADoor(F)) return false;
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);

		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done);
		TestTrue(TEXT("running: Chapter completed though its prerequisite had stopped being met"), F.IsCompleted(TAG_StepGate_Chapter));
		TestTrue(TEXT("running: Source went Live"), F.IsLive(TAG_StepGate_Source));
	}
	return true;
}

/** Block refuses Resolve Quest on a Quest too, with or without Force Forward Activation. Nothing inside it is touched. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockRefusesResolveQuestOnAQuest,
	"SimpleQuest.StepGate.BlockRefusesResolveQuestOnAQuest", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockRefusesResolveQuestOnAQuest::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	AddExpectedMessagePlain(TEXT("refused - it is Blocked"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);

	for (const bool bForce : { false, true })
	{
		const TCHAR* Which = bForce ? TEXT("forced") : TEXT("not forced");
		const auto Label = [Which](const TCHAR* Claim) { return FString::Printf(TEXT("%s: %s"), Which, Claim); };

		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.Block(TAG_StepGate_Chapter);
		if (!TestTrue(*Label(TEXT("Chapter is Blocked")), F.IsBlocked(TAG_StepGate_Chapter))) return false;

		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done, bForce);
		TestFalse(*Label(TEXT("Chapter completed while Blocked")), F.IsCompleted(TAG_StepGate_Chapter));
		TestTrue(*Label(TEXT("Inner is still Live after the refusal")), F.IsLive(TAG_StepGate_Inner));
	}
	return true;
}

/**
 * Resolving a Linked Questline completes the questline it places as well: its Completed state, its recorded outcome, and one
 * COMPLETED on its own tag. While it is placed only once, naming that tag does the same as naming the placement.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestCompletesALinkedQuestline,
	"SimpleQuest.StepGate.ResolveQuestCompletesALinkedQuestline", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestCompletesALinkedQuestline::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const bool bByItsOwnTag : { false, true })
	{
		const TCHAR* Which = bByItsOwnTag ? TEXT("by its own tag") : TEXT("by its placement's tag");
		const auto Label = [Which](const TCHAR* Claim) { return FString::Printf(TEXT("%s: %s"), Which, Claim); };

		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::MakeLinkedQuestline(F.Chapter, TAG_StepGate_Linked);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::WireOutcome(F.Chapter, TAG_StepGate_Done, TAG_StepGate_Source);
		F.Register();
		F.ListenByName({ TAG_StepGate_Linked });
		if (!F.StartLive(*this, F.Chapter)) return false;
		if (!TestTrue(*Label(TEXT("the linked questline is Live while its placement is")), F.IsLive(TAG_StepGate_Linked))) return false;

		F.Resolve(bByItsOwnTag ? TAG_StepGate_Linked : TAG_StepGate_Chapter, TAG_StepGate_Done);
		TestTrue(*Label(TEXT("the placement completed")), F.IsCompleted(TAG_StepGate_Chapter));
		TestTrue(*Label(TEXT("the linked questline completed")), F.IsCompleted(TAG_StepGate_Linked));
		TestTrue(*Label(TEXT("quest state has the linked questline's outcome")),
			F.QuestState->HasResolvedWith(TAG_StepGate_Linked, TAG_StepGate_Done));
		TestEqual(*Label(TEXT("COMPLETED events on the linked questline's tag")), F.Listener->Count(TEXT("StepGateLinked Ended")), 1);
		TestFalse(*Label(TEXT("the linked questline is Live after it was resolved")), F.IsLive(TAG_StepGate_Linked));
		TestFalse(*Label(TEXT("Inner is Live after the questline around it was resolved")), F.IsLive(TAG_StepGate_Inner));
		TestTrue(*Label(TEXT("Source, which the placement's outcome is wired to, went Live")), F.IsLive(TAG_StepGate_Source));
	}
	{
		// Placed twice, the questline's own tag doesn't say which placement is meant.
		AddExpectedMessagePlain(TEXT("Use the tag of the placement"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::MakeLinkedQuestline(F.Chapter, TAG_StepGate_Linked);
		FQuestStepGateTestAccess::MakeLinkedQuestline(F.Nested, TAG_StepGate_Linked);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;

		F.Resolve(TAG_StepGate_Linked, TAG_StepGate_Done);
		TestFalse(TEXT("placed twice: the linked questline completed"), F.IsCompleted(TAG_StepGate_Linked));
		TestFalse(TEXT("placed twice: Chapter completed"), F.IsCompleted(TAG_StepGate_Chapter));
		TestTrue(TEXT("placed twice: Inner is still Live"), F.IsLive(TAG_StepGate_Inner));
	}
	return true;
}

/** Resolving a questline that was started on its own ends what runs in it, then completes it once, with what the caller passed. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestCompletesAQuestline,
	"SimpleQuest.StepGate.ResolveQuestCompletesAQuestline", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestCompletesAQuestline::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
	F.ListenByName({ TAG_StepGate_Questline, TAG_StepGate_Gated });
	FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
	if (!TestTrue(TEXT("the questline is Live once started"), F.IsLive(TAG_StepGate_Questline))) return false;
	const UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
	if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;

	FQuestEventPayload Details;
	Details.CustomTag = TAG_StepGate_Other;
	F.Resolve(TAG_StepGate_Questline, TAG_StepGate_Done, false, Details);
	TestEqual(TEXT("times Gated's objective was told it was interrupted"), Objective->Interruptions, 1);
	TestFalse(TEXT("Gated is Live after its questline was resolved"), F.IsLive(TAG_StepGate_Gated));
	TestEqual(TEXT("the events the questline's and Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Gated Deactivated, StepGateFixture Ended")));
	TestTrue(TEXT("the questline completed"), F.IsCompleted(TAG_StepGate_Questline));
	TestFalse(TEXT("the questline is Live after it was resolved"), F.IsLive(TAG_StepGate_Questline));
	TestTrue(TEXT("quest state has the questline's outcome"), F.QuestState->HasResolvedWith(TAG_StepGate_Questline, TAG_StepGate_Done));
	if (TestEqual(TEXT("COMPLETED events for the questline"), F.Listener->Completions.Num(), 1))
	{
		TestTrue(TEXT("COMPLETED carries the caller's custom tag"), F.Listener->Completions[0].Payload.CustomTag == TAG_StepGate_Other);
	}
	return true;
}

/**
 * A Quest can run more than once, and Resolve Quest goes by its latest run. One that finished and was started again is active. One
 * that finished while something inside it still runs has finished, so completing it again takes Force Forward Activation.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestGoesByTheLatestRun,
	"SimpleQuest.StepGate.ResolveQuestGoesByAQuestsLatestRun", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestGoesByTheLatestRun::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	AddExpectedMessagePlain(TEXT("it has already finished"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::WireExit(F.Inner, TAG_StepGate_Done, TAG_StepGate_Chapter);
		FQuestStepGateTestAccess::WireOutcome(F.Chapter, TAG_StepGate_Other, TAG_StepGate_Gated);
		F.Register();
		F.ListenByName({ TAG_StepGate_Chapter });
		if (!F.StartLive(*this, F.Chapter) || !F.CompleteObjective(*this, F.Inner)) return false;
		if (!TestTrue(TEXT("started again: Chapter completed through its own exit"), F.IsCompleted(TAG_StepGate_Chapter))) return false;
		if (!F.StartLive(*this, F.Chapter)) return false;

		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other);
		TestEqual(TEXT("started again: COMPLETED events for Chapter across both runs"), F.Listener->Completions.Num(), 2);
		TestFalse(TEXT("started again: Inner is Live after Chapter was resolved"), F.IsLive(TAG_StepGate_Inner));
		TestTrue(TEXT("started again: Gated, which the second outcome is wired to, went Live"), F.IsLive(TAG_StepGate_Gated));
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireExit(F.Inner, TAG_StepGate_Done, TAG_StepGate_Chapter);
		FQuestStepGateTestAccess::WireOutcome(F.Chapter, TAG_StepGate_Other, TAG_StepGate_Gated);
		F.Register();
		F.ListenByName({ TAG_StepGate_Chapter });
		if (!F.StartLive(*this, F.Chapter) || !F.CompleteObjective(*this, F.Inner)) return false;
		if (!TestTrue(TEXT("still running inside: Chapter completed through its own exit"), F.IsCompleted(TAG_StepGate_Chapter))) return false;
		if (!TestTrue(TEXT("still running inside: Deep is Live after Chapter completed"), F.IsLive(TAG_StepGate_Deep))) return false;

		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other);
		TestEqual(TEXT("still running inside: COMPLETED events for Chapter when not forced"), F.Listener->Completions.Num(), 1);
		TestTrue(TEXT("still running inside: Deep is Live after the refusal"), F.IsLive(TAG_StepGate_Deep));

		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other, true);
		TestEqual(TEXT("still running inside: COMPLETED events for Chapter once forced"), F.Listener->Completions.Num(), 2);
		TestFalse(TEXT("still running inside: Deep is Live after Chapter was forced"), F.IsLive(TAG_StepGate_Deep));
		TestTrue(TEXT("still running inside: Gated went Live"), F.IsLive(TAG_StepGate_Gated));
	}
	return true;
}

/**
 * An objective inside the Quest can act on the Quest from its own cleanup, while Resolve Quest is still ending what is inside. If it
 * ends the Quest, there is nothing left to complete. If it reaches the Quest's own exit, or resolves the Quest itself, the Quest
 * still completes only once, with the outcome the first call named, and whatever that objective's outcome is wired to inside the
 * Quest doesn't start. If it ends a Quest further in, that one hears it only once. The same goes for a questline's own exit.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestAllowsForCleanupInside,
	"SimpleQuest.StepGate.ResolveQuestAllowsForCleanupInsideAQuest", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestAllowsForCleanupInside::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		F.ListenByName({ TAG_StepGate_Chapter });
		if (!F.StartLive(*this, F.Chapter)) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Inner);
		if (!TestNotNull(TEXT("Inner's live test objective"), Objective)) return false;
		Objective->WhenInterrupted = [&F]() { F.DeactivateWithInnerGraphs(TAG_StepGate_Chapter); };

		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done);
		TestEqual(TEXT("ends the Quest: times Inner's objective was told it was interrupted"), Objective->Interruptions, 1);
		TestFalse(TEXT("ends the Quest: Chapter completed"), F.IsCompleted(TAG_StepGate_Chapter));
		TestEqual(TEXT("ends the Quest: COMPLETED events for Chapter"), F.Listener->Count(TEXT("Chapter Ended")), 0);
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::WireExit(F.Inner, TAG_StepGate_Done, TAG_StepGate_Chapter);
		FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		F.Register();
		F.ListenByName({ TAG_StepGate_Chapter });
		if (!F.StartLive(*this, F.Chapter)) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Inner);
		if (!TestNotNull(TEXT("Inner's live test objective"), Objective)) return false;
		Objective->WhenInterrupted = [Objective]() { Objective->CompleteNow(TAG_StepGate_Done); };

		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other);
		TestTrue(TEXT("completes the Quest: the objective's own completion was accepted"), Objective->HasCompleted());
		if (TestEqual(TEXT("completes the Quest: COMPLETED events for Chapter"), F.Listener->Count(TEXT("Chapter Ended")), 1))
		{
			TestTrue(TEXT("completes the Quest: COMPLETED carries the outcome given to Resolve Quest"),
				F.Listener->Completions[0].OutcomeTag == TAG_StepGate_Other);
		}
		TestFalse(TEXT("completes the Quest: Chapter is Live"), F.IsLive(TAG_StepGate_Chapter));
		TestFalse(TEXT("completes the Quest: Deep, which the objective's completion leads to, went Live"), F.IsLive(TAG_StepGate_Deep));
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		F.ListenByName({ TAG_StepGate_Chapter });
		if (!F.StartLive(*this, F.Chapter)) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Inner);
		if (!TestNotNull(TEXT("Inner's live test objective"), Objective)) return false;
		Objective->WhenInterrupted = [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done); };

		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other);
		TestEqual(TEXT("resolves the Quest again: times Inner's objective was told it was interrupted"), Objective->Interruptions, 1);
		if (TestEqual(TEXT("resolves the Quest again: COMPLETED events for Chapter"), F.Listener->Count(TEXT("Chapter Ended")), 1))
		{
			TestTrue(TEXT("resolves the Quest again: COMPLETED carries the outcome the first call named"),
				F.Listener->Completions[0].OutcomeTag == TAG_StepGate_Other);
		}
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		F.Register();
		F.ListenByName({ TAG_StepGate_Nested });
		if (!F.StartLive(*this, F.Chapter)) return false;
		if (!TestTrue(TEXT("ends a Quest inside: Nested is Live once Chapter starts"), F.IsLive(TAG_StepGate_Nested))) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Inner);
		if (!TestNotNull(TEXT("Inner's live test objective"), Objective)) return false;
		Objective->WhenInterrupted = [&F]() { F.Deactivate(TAG_StepGate_Nested); };

		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done);
		TestEqual(TEXT("ends a Quest inside: times Inner's objective was told it was interrupted"), Objective->Interruptions, 1);
		TestEqual(TEXT("ends a Quest inside: DEACTIVATED events for Nested"), F.Listener->Count(TEXT("Nested Deactivated")), 1);
		TestTrue(TEXT("ends a Quest inside: Chapter completed"), F.IsCompleted(TAG_StepGate_Chapter));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		FQuestStepGateTestAccess::WireQuestlineExit(F.Gated, TAG_StepGate_Done, TAG_StepGate_Questline);
		F.ListenByName({ TAG_StepGate_Questline });
		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
		if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;
		Objective->WhenInterrupted = [Objective]() { Objective->CompleteNow(TAG_StepGate_Done); };

		F.Resolve(TAG_StepGate_Questline, TAG_StepGate_Other);
		TestTrue(TEXT("completes the questline: the objective's own completion was accepted"), Objective->HasCompleted());
		if (TestEqual(TEXT("completes the questline: COMPLETED events for the questline"), F.Listener->Count(TEXT("StepGateFixture Ended")), 1))
		{
			TestTrue(TEXT("completes the questline: COMPLETED carries the outcome given to Resolve Quest"),
				F.Listener->Completions.Last().OutcomeTag == TAG_StepGate_Other);   // the last one, because Gated's own comes first
		}
	}
	return true;
}

/**
 * Ending a questline's run ends what is in it for good. An objective can finish from its own cleanup, or meet a prerequisite that
 * something else is waiting on, and neither may start anything in the run that is ending. A Quest that had started hears that it
 * ended even if nothing inside it was running, and so does the questline.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_EndQuestlineRunStartsNothing,
	"SimpleQuest.StepGate.EndQuestlineRunStartsNothingInTheRun", QuestStepGateTest::Flags)
bool FQuestStepGate_EndQuestlineRunStartsNothing::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Source);
		F.Register();
		if (!F.StartLive(*this, F.Gated)) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
		if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;
		Objective->WhenInterrupted = [Objective]() { Objective->CompleteNow(TAG_StepGate_Done); };

		FQuestStepGateTestAccess::EndQuestlineRun(F.Manager, F.Graph.Get());
		TestTrue(TEXT("finishing in cleanup: the objective's own completion was accepted"), Objective->HasCompleted());
		TestFalse(TEXT("finishing in cleanup: Source, which that outcome is wired to, went Live"), F.IsLive(TAG_StepGate_Source));
		TestFalse(TEXT("finishing in cleanup: the questline is Live after its run ended"), F.IsLive(TAG_StepGate_Questline));
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::Prerequisites(F.Nested).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		if (!TestTrue(TEXT("opening the door in cleanup: Nested waits for its prerequisite"), F.IsWaiting(F.Nested))) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Inner);
		if (!TestNotNull(TEXT("Inner's live test objective"), Objective)) return false;
		Objective->WhenInterrupted = [&F]() { F.WorldState->AddFact(TAG_StepGate_DoorOpen); };

		FQuestStepGateTestAccess::EndQuestlineRun(F.Manager, F.Graph.Get());
		TestEqual(TEXT("opening the door in cleanup: times Inner's objective was told it was interrupted"), Objective->Interruptions, 1);
		TestFalse(TEXT("opening the door in cleanup: Deep went Live"), F.IsLive(TAG_StepGate_Deep));
		TestFalse(TEXT("opening the door in cleanup: Nested started"), FQuestLifecycleQuery::IsStarted(F.WorldState, TAG_StepGate_Nested));
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Chapter);
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::Prerequisites(F.Nested).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.ListenByName({ TAG_StepGate_Chapter, TAG_StepGate_Questline });
		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		F.Deactivate(TAG_StepGate_Gated);   // a questline is Live from its start until a Step in it ends, so one has to
		if (!TestTrue(TEXT("nothing running: Nested waits for its prerequisite"), F.IsWaiting(F.Nested))) return false;
		if (!TestFalse(TEXT("nothing running: the questline is Live"), F.IsLive(TAG_StepGate_Questline))) return false;

		FQuestStepGateTestAccess::EndQuestlineRun(F.Manager, F.Graph.Get());
		TestEqual(TEXT("nothing running: DEACTIVATED events for Chapter"), F.Listener->Count(TEXT("Chapter Deactivated")), 1);
		TestEqual(TEXT("nothing running: DEACTIVATED events for the questline"), F.Listener->Count(TEXT("StepGateFixture Deactivated")), 1);
	}
	return true;
}

/**
 * ACTIVATED and STARTED go out while a Step is still starting, and a subscriber to either can end the Step on the spot. The start goes
 * no further then: it gets no objective, which could complete the Step a second time. It is in the Step's history all the same, and was
 * before its first event went out. If the subscriber also starts the Step again, that is a second start.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_EndingAStepWhileItStarts,
	"SimpleQuest.StepGate.EndingAStepWhileItStartsStopsTheStart", QuestStepGateTest::Flags)
bool FQuestStepGate_EndingAStepWhileItStarts::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const FString EventName : { TEXT("Activated"), TEXT("Started") })
	{
		const FString Answered = TEXT("Source ") + EventName;
		const FString HeardFirst = EventName == TEXT("Activated") ? TEXT("Source Activated") : TEXT("Source Activated, Source Started");
		{
			FFixture F;
			if (!F.Build(*this)) return false;
			FQuestStepGateTestAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Gated);
			F.Register();
			F.FollowByName({ TAG_StepGate_Source });
			int32 StartsByThen = 0;
			F.Listener->Answers.Add(Answered, [&F, &StartsByThen]()
			{
				StartsByThen = F.StartsOf(TAG_StepGate_Source);
				F.Resolve(TAG_StepGate_Source, TAG_StepGate_Done);
			});

			F.RequestActivation(TAG_StepGate_Source);
			const FString Case = TEXT("resolved on ") + EventName + TEXT(": ");
			TestEqual(*(Case + TEXT("starts in Source's history when that event went out")), StartsByThen, 1);
			TestEqual(*(Case + TEXT("the events Source's subscribers heard, in order")), F.Listener->SequenceText(),
				HeardFirst + TEXT(", Source Ended"));
			TestNull(*(Case + TEXT("Source's objective")), F.LiveObjective(F.Source));
			TestFalse(*(Case + TEXT("Source is Live")), F.IsLive(TAG_StepGate_Source));
			TestEqual(*(Case + TEXT("starts in Source's history")), F.StartsOf(TAG_StepGate_Source), 1);
			TestEqual(*(Case + TEXT("ENTRY RECORDED events for Source")), F.AnnouncedStartsOf(TAG_StepGate_Source), 1);
			TestTrue(*(Case + TEXT("Gated, which the outcome is wired to, went Live")), F.IsLive(TAG_StepGate_Gated));
		}
		{
			FFixture F;
			if (!F.Build(*this)) return false;
			F.Register();
			F.FollowByName({ TAG_StepGate_Source });
			F.Listener->Answers.Add(Answered, [&F]() { F.Deactivate(TAG_StepGate_Source); });

			F.RequestActivation(TAG_StepGate_Source);
			const FString Case = TEXT("deactivated on ") + EventName + TEXT(": ");
			TestEqual(*(Case + TEXT("the events Source's subscribers heard, in order")), F.Listener->SequenceText(),
				HeardFirst + TEXT(", Source Deactivated"));
			TestNull(*(Case + TEXT("Source's objective")), F.LiveObjective(F.Source));
			TestFalse(*(Case + TEXT("Source is Live")), F.IsLive(TAG_StepGate_Source));
			TestEqual(*(Case + TEXT("starts in Source's history")), F.StartsOf(TAG_StepGate_Source), 1);
		}
		{
			FFixture F;
			if (!F.Build(*this)) return false;
			F.Register();
			F.FollowByName({ TAG_StepGate_Source });
			const UQuestObjective* SecondObjective = nullptr;
			F.Listener->Answers.Add(Answered, [&F, &SecondObjective]()
			{
				F.Deactivate(TAG_StepGate_Source);
				F.RequestActivation(TAG_StepGate_Source);
				SecondObjective = F.LiveObjective(F.Source);
			});

			F.RequestActivation(TAG_StepGate_Source);
			const FString Case = TEXT("deactivated and started again on ") + EventName + TEXT(": ");
			TestEqual(*(Case + TEXT("the events Source's subscribers heard, in order")), F.Listener->SequenceText(),
				HeardFirst + TEXT(", Source Deactivated, Source Activated, Source Started"));
			TestTrue(*(Case + TEXT("Source is Live")), F.IsLive(TAG_StepGate_Source));
			if (!TestNotNull(*(Case + TEXT("the second start's objective")), SecondObjective)) return false;
			TestTrue(*(Case + TEXT("Source still has the second start's objective")), F.LiveObjective(F.Source) == SecondObjective);
			TestEqual(*(Case + TEXT("starts in Source's history")), F.StartsOf(TAG_StepGate_Source), 2);
			F.FireTrigger(TAG_StepGate_Source);
			TestEqual(*(Case + TEXT("units that reached Source's objective from one trigger fire")), F.ObjectiveOf(F.Source)->FiresReceived, 1);
		}
		{
			// Reset Quest State ends every run without publishing anything, and what was starting must not carry over into the new game.
			FFixture F;
			if (!F.Build(*this)) return false;
			F.Register();
			F.FollowByName({ TAG_StepGate_Source });
			F.Listener->Answers.Add(Answered, [&F]() { FQuestStepGateTestAccess::StartANewGame(F.Manager); });

			F.RequestActivation(TAG_StepGate_Source);
			const FString Case = TEXT("a new game on ") + EventName + TEXT(": ");
			TestEqual(*(Case + TEXT("the events Source's subscribers heard, in order")), F.Listener->SequenceText(), HeardFirst);
			TestNull(*(Case + TEXT("Source's objective")), F.LiveObjective(F.Source));
			TestFalse(*(Case + TEXT("Source counts as having started")), F.IsStarted(TAG_StepGate_Source));
			TestEqual(*(Case + TEXT("starts in Source's history")), F.StartsOf(TAG_StepGate_Source), 0);
			TestEqual(*(Case + TEXT("ENTRY RECORDED events for Source")), F.AnnouncedStartsOf(TAG_StepGate_Source), 0);
		}
	}
	{
		// Between ACTIVATED and STARTED, a Step reports a prerequisite that changed in the meantime.
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Source).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		F.FollowByName({ TAG_StepGate_Source });
		F.Signals->SubscribeMessage<FQuestPrereqStatusFlippedEvent>(TAG_StepGate_Source, F.Listener.Get(),
			&UQuestStepGateTestListener::OnPrereqStatusFlipped);
		F.Listener->Answers.Add(TEXT("Source Activated"), [&F]() { F.WorldState->AddFact(TAG_StepGate_DoorOpen); });
		F.Listener->Answers.Add(TEXT("PrereqsMet"), [&F]() { F.Resolve(TAG_StepGate_Source, TAG_StepGate_Done); });

		F.RequestActivation(TAG_StepGate_Source);
		TestEqual(TEXT("resolved once its prerequisite is met: the events Source's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Source Activated, PrereqsMet, Source Ended")));
		TestNull(TEXT("resolved once its prerequisite is met: Source's objective"), F.LiveObjective(F.Source));
	}
	{
		// A Step that has ended reports nothing about its prerequisites, even if they changed while it was starting.
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Source).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		F.FollowByName({ TAG_StepGate_Source });
		F.Signals->SubscribeMessage<FQuestPrereqStatusFlippedEvent>(TAG_StepGate_Source, F.Listener.Get(),
			&UQuestStepGateTestListener::OnPrereqStatusFlipped);
		F.Listener->Answers.Add(TEXT("Source Activated"), [&F]()
		{
			F.Deactivate(TAG_StepGate_Source);
			F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		});

		F.RequestActivation(TAG_StepGate_Source);
		TestEqual(TEXT("deactivated, then its prerequisite is met: the events Source's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Source Activated, Source Deactivated")));
		TestFalse(TEXT("deactivated, then its prerequisite is met: the manager still watches its prerequisites"),
			FQuestStepGateTestAccess::IsWatchingPrerequisites(F.Manager, TAG_StepGate_Source));
	}
	{
		// The completion is accepted but has to wait, so the Step does start. Its objective would have nothing left to do.
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Source).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		F.FollowByName({ TAG_StepGate_Source });
		F.Listener->Answers.Add(TEXT("Source Activated"), [&F]() { F.Resolve(TAG_StepGate_Source, TAG_StepGate_Done); });

		F.RequestActivation(TAG_StepGate_Source);
		TestTrue(TEXT("resolved with its prerequisite unmet: the manager holds the completion"), F.IsHolding(TAG_StepGate_Source));
		TestNull(TEXT("resolved with its prerequisite unmet: Source's objective"), F.LiveObjective(F.Source));
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestEqual(TEXT("resolved with its prerequisite unmet: the events Source's subscribers had heard once it was met"),
			F.Listener->SequenceText(), FString(TEXT("Source Activated, Source Started, Source Ended")));
	}
	return true;
}

/**
 * The same for a Quest. Resolved from its own ACTIVATED or STARTED, it starts nothing inside it. Resolved from an event of the first
 * thing it starts, it doesn't go on to start the rest. Only Steps and Quests are left out: a reward or a fact that its Start leads to
 * still happens, as it would have if Resolve Quest had been called a frame later. Deactivate Quest stops the start altogether.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_EndingAQuestWhileItStarts,
	"SimpleQuest.StepGate.EndingAQuestWhileItStartsStopsTheStart", QuestStepGateTest::Flags)
bool FQuestStepGate_EndingAQuestWhileItStarts::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const FString EventName : { TEXT("Activated"), TEXT("Started") })
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Reward = nullptr;
		const FName RewardKey = F.AddUtility(TAG_StepGate_Chapter, Reward);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, RewardKey);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireForward(Reward, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::WireOutcome(F.Chapter, TAG_StepGate_Done, TAG_StepGate_Source);
		F.Register();
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested });
		int32 StartsByThen = 0;
		F.Listener->Answers.Add(TEXT("Chapter ") + EventName, [&F, &StartsByThen]()
		{
			StartsByThen = F.StartsOf(TAG_StepGate_Chapter);
			F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done);
		});

		F.RequestActivation(TAG_StepGate_Chapter);
		const FString Case = TEXT("resolved on ") + EventName + TEXT(": ");
		TestEqual(*(Case + TEXT("starts in Chapter's history when that event went out")), StartsByThen, 1);
		TestEqual(*(Case + TEXT("the events everyone's subscribers heard, in order")), F.Listener->SequenceText(),
			(EventName == TEXT("Activated") ? FString(TEXT("Chapter Activated")) : FString(TEXT("Chapter Activated, Chapter Started")))
				+ TEXT(", Chapter Ended"));
		TestFalse(*(Case + TEXT("Chapter is Live")), F.IsLive(TAG_StepGate_Chapter));
		TestEqual(*(Case + TEXT("starts in Chapter's history")), F.StartsOf(TAG_StepGate_Chapter), 1);
		TestEqual(*(Case + TEXT("ENTRY RECORDED events for Chapter")), F.AnnouncedStartsOf(TAG_StepGate_Chapter), 1);
		TestTrue(*(Case + TEXT("Chapter counts as having started")), F.IsStarted(TAG_StepGate_Chapter));
		TestTrue(*(Case + TEXT("Source, which the outcome is wired to, went Live")), F.IsLive(TAG_StepGate_Source));
		TestEqual(*(Case + TEXT("times the reward that Chapter's Start leads to was granted")), Reward->TimesActivated, 1);
	}
	FString HeardSoFar;
	for (const FString Event : { TEXT("Chapter Activated"), TEXT("Chapter Started"), TEXT("Inner Activated"), TEXT("Inner Started") })
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Reward = nullptr;
		const FName RewardKey = F.AddUtility(TAG_StepGate_Chapter, Reward);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, RewardKey);
		F.Register();
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner });
		F.Listener->Answers.Add(Event, [&F]() { FQuestStepGateTestAccess::StartANewGame(F.Manager); });

		F.RequestActivation(TAG_StepGate_Chapter);
		const FString Case = TEXT("a new game on ") + Event + TEXT(": ");
		HeardSoFar += (HeardSoFar.IsEmpty() ? TEXT("") : TEXT(", ")) + Event;
		TestEqual(*(Case + TEXT("the events Chapter's and Inner's subscribers heard, in order")), F.Listener->SequenceText(), HeardSoFar);
		TestFalse(*(Case + TEXT("Chapter counts as having started")), F.IsStarted(TAG_StepGate_Chapter));
		TestEqual(*(Case + TEXT("starts in Chapter's history")), F.StartsOf(TAG_StepGate_Chapter), 0);
		TestEqual(*(Case + TEXT("ENTRY RECORDED events for Chapter")), F.AnnouncedStartsOf(TAG_StepGate_Chapter), 0);
		TestEqual(*(Case + TEXT("times the reward that Chapter's Start leads to was granted")), Reward->TimesActivated, 0);
	}
	{
		// Two starts, so two in its history, and each grants what Start leads to. Only the second is still running.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Reward = nullptr;
		const FName RewardKey = F.AddUtility(TAG_StepGate_Chapter, Reward);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, RewardKey);
		F.Register();
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner });
		F.Listener->Answers.Add(TEXT("Chapter Activated"), [&F]()
		{
			F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done);
			F.RequestActivation(TAG_StepGate_Chapter);
		});

		F.RequestActivation(TAG_StepGate_Chapter);
		TestEqual(TEXT("resolved and started again: the events Chapter's and Inner's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Chapter Activated, Chapter Ended, Chapter Activated, Chapter Started, Inner Activated, Inner Started")));
		TestEqual(TEXT("resolved and started again: starts in Chapter's history"), F.StartsOf(TAG_StepGate_Chapter), 2);
		TestEqual(TEXT("resolved and started again: times the reward that Chapter's Start leads to was granted"), Reward->TimesActivated, 2);
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Reward = nullptr;
		const FName RewardKey = F.AddUtility(TAG_StepGate_Chapter, Reward);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, RewardKey);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		F.Register();
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested, TAG_StepGate_Deep });
		F.Listener->Answers.Add(TEXT("Inner Started"), [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done); });

		F.RequestActivation(TAG_StepGate_Chapter);
		TestEqual(TEXT("resolved from inside: the events everyone's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Chapter Activated, Chapter Started, Inner Activated, Inner Started, Inner Deactivated, Chapter Ended")));
		TestNull(TEXT("resolved from inside: Inner's objective"), F.LiveObjective(F.Inner));
		TestFalse(TEXT("resolved from inside: Chapter is Live"), F.IsLive(TAG_StepGate_Chapter));
		TestEqual(TEXT("resolved from inside: starts in Chapter's history"), F.StartsOf(TAG_StepGate_Chapter), 1);
		TestEqual(TEXT("resolved from inside: times the reward that Chapter's Start leads to was granted"), Reward->TimesActivated, 1);
	}
	{
		// Deactivate Quest with Deactivate Inner Graphs ends what already runs inside, and the rest of the start with it.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Reward = nullptr;
		const FName RewardKey = F.AddUtility(TAG_StepGate_Chapter, Reward);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, RewardKey);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		F.Register();
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested, TAG_StepGate_Deep });
		F.Listener->Answers.Add(TEXT("Inner Started"), [&F]() { F.DeactivateWithInnerGraphs(TAG_StepGate_Chapter); });

		F.RequestActivation(TAG_StepGate_Chapter);
		TestEqual(TEXT("deactivated from inside: the events everyone's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Chapter Activated, Chapter Started, Inner Activated, Inner Started, Inner Deactivated, Chapter Deactivated")));
		TestNull(TEXT("deactivated from inside: Inner's objective"), F.LiveObjective(F.Inner));
		TestFalse(TEXT("deactivated from inside: Deep, further along the start, is Live"), F.IsLive(TAG_StepGate_Deep));
		TestEqual(TEXT("deactivated from inside: times the reward that Chapter's Start leads to was granted"), Reward->TimesActivated, 1);
	}
	{
		// Without the option, Inner keeps Chapter running, so the deactivation ends nothing and the start goes on.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Reward = nullptr;
		const FName RewardKey = F.AddUtility(TAG_StepGate_Chapter, Reward);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, RewardKey);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		F.Register();
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested, TAG_StepGate_Deep });
		F.Listener->Answers.Add(TEXT("Inner Started"), [&F]() { F.Deactivate(TAG_StepGate_Chapter); });

		F.RequestActivation(TAG_StepGate_Chapter);
		TestEqual(TEXT("asked to deactivate from inside, and kept running: the events everyone's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Chapter Activated, Chapter Started, Inner Activated, Inner Started, Nested Activated, Nested Started, Deep Activated, Deep Started")));
		TestEqual(TEXT("asked to deactivate from inside, and kept running: times the reward that Chapter's Start leads to was granted"), Reward->TimesActivated, 1);
	}
	// Chapter isn't what is resolved this time, but it ends with the questline around it.
	struct FQuestlineCase { const TCHAR* ResolvedOn; const TCHAR* Heard; };
	for (const FQuestlineCase& Case : {
		FQuestlineCase{ TEXT("Chapter Activated"), TEXT("Chapter Activated, Chapter Deactivated") },
		FQuestlineCase{ TEXT("Inner Started"),
			TEXT("Chapter Activated, Chapter Started, Inner Activated, Inner Started, Inner Deactivated, Chapter Deactivated") } })
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Chapter);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		F.FollowByName({ TAG_StepGate_Questline, TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested });
		F.Listener->Answers.Add(Case.ResolvedOn, [&F]() { F.Resolve(TAG_StepGate_Questline, TAG_StepGate_Done); });

		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		TestEqual(*FString::Printf(TEXT("its questline resolved on %s: the events everyone's subscribers heard, in order"), Case.ResolvedOn),
			F.Listener->SequenceText(),
			FString::Printf(TEXT("StepGateFixture Activated, StepGateFixture Started, %s, StepGateFixture Ended"), Case.Heard));
	}
	return true;
}

/**
 * And for a questline that is started on its own. Ending its run stops its start as Resolve Quest does, and deactivating it stops the
 * start altogether. It counts as started whichever it was, so a later Start Questline skips it as it would any other. In a new game it
 * has never started, so there Start Questline starts it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_EndingAQuestlineWhileItStarts,
	"SimpleQuest.StepGate.EndingAQuestlineWhileItStartsStopsTheStart", QuestStepGateTest::Flags)
bool FQuestStepGate_EndingAQuestlineWhileItStarts::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	struct FEnding
	{
		const TCHAR* Name;
		TFunction<void(FFixture&)> End;
		const TCHAR* HeardOnItsOwnEvents;   // what comes after the questline's own ACTIVATED or STARTED. Null when nothing can come of it there
		const TCHAR* HeardFromInside;       // what comes after the first Step's STARTED
		int32 RewardsFromInside;            // how often what else the questline's Start leads to is granted then
	};
	const FEnding Endings[] = {
		{ TEXT("resolved"), [](FFixture& F) { F.Resolve(TAG_StepGate_Questline, TAG_StepGate_Done); },
			TEXT(", StepGateFixture Ended"), TEXT(", Gated Deactivated, StepGateFixture Ended"), 1 },
		{ TEXT("run ended"), [](FFixture& F) { FQuestStepGateTestAccess::EndQuestlineRun(F.Manager, F.Graph.Get()); },
			TEXT(", StepGateFixture Deactivated"), TEXT(", Gated Deactivated, StepGateFixture Deactivated"), 1 },
		{ TEXT("deactivated"), [](FFixture& F) { F.DeactivateWithInnerGraphs(TAG_StepGate_Questline); },
			nullptr, TEXT(", Gated Deactivated, StepGateFixture Deactivated"), 1 },
	};

	for (const FEnding& Ending : Endings)
	{
		for (const FString EventName : { TEXT("Activated"), TEXT("Started") })
		{
			if (!Ending.HeardOnItsOwnEvents) continue;

			FFixture F;
			if (!F.Build(*this)) return false;
			UQuestStepGateTestUtility* Reward = nullptr;
			const FName RewardKey = F.AddUtility(TAG_StepGate_Questline, Reward);
			FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
			FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), RewardKey);
			F.FollowByName({ TAG_StepGate_Questline, TAG_StepGate_Gated });
			int32 StartsByThen = 0;
			F.Listener->Answers.Add(TEXT("StepGateFixture ") + EventName, [&F, &Ending, &StartsByThen]()
			{
				StartsByThen = F.StartsOf(TAG_StepGate_Questline);
				Ending.End(F);
			});

			FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
			const FString Case = FString(Ending.Name) + TEXT(" on ") + EventName + TEXT(": ");
			TestEqual(*(Case + TEXT("starts in the questline's history when that event went out")), StartsByThen, 1);
			TestEqual(*(Case + TEXT("starts in the questline's history")), F.StartsOf(TAG_StepGate_Questline), 1);
			TestEqual(*(Case + TEXT("ENTRY RECORDED events for the questline")), F.AnnouncedStartsOf(TAG_StepGate_Questline), 1);
			TestEqual(*(Case + TEXT("times the reward that the questline's Start leads to was granted")), Reward->TimesActivated, 1);
			const FString Heard = (EventName == TEXT("Activated") ? FString(TEXT("StepGateFixture Activated"))
				: FString(TEXT("StepGateFixture Activated, StepGateFixture Started"))) + Ending.HeardOnItsOwnEvents;
			TestEqual(*(Case + TEXT("the events the questline's and Gated's subscribers heard, in order")), F.Listener->SequenceText(), Heard);
			TestFalse(*(Case + TEXT("the questline is Live")), F.IsLive(TAG_StepGate_Questline));

			FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
			TestEqual(*(Case + TEXT("the events they had heard once it was started again")), F.Listener->SequenceText(), Heard);
		}

		FFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Reward = nullptr;
		const FName RewardKey = F.AddUtility(TAG_StepGate_Questline, Reward);
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Source);
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), RewardKey);
		F.FollowByName({ TAG_StepGate_Questline, TAG_StepGate_Gated, TAG_StepGate_Source });
		F.Listener->Answers.Add(TEXT("Gated Started"), [&F, &Ending]() { Ending.End(F); });

		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		const FString Case = FString(Ending.Name) + TEXT(" from inside: ");
		TestEqual(*(Case + TEXT("the events everyone's subscribers heard, in order")), F.Listener->SequenceText(),
			FString(TEXT("StepGateFixture Activated, StepGateFixture Started, Gated Activated, Gated Started")) + Ending.HeardFromInside);
		TestFalse(*(Case + TEXT("Source, the next Step to start, is Live")), F.IsLive(TAG_StepGate_Source));
		TestEqual(*(Case + TEXT("times the reward that the questline's Start leads to was granted")), Reward->TimesActivated,
			Ending.RewardsFromInside);
	}

	for (const FString EventName : { TEXT("Activated"), TEXT("Started") })
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		F.FollowByName({ TAG_StepGate_Questline, TAG_StepGate_Gated });
		F.Listener->Answers.Add(TEXT("StepGateFixture ") + EventName, [&F]() { FQuestStepGateTestAccess::StartANewGame(F.Manager); });

		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		const FString Case = TEXT("a new game on ") + EventName + TEXT(": ");
		const FString Heard = EventName == TEXT("Activated") ? TEXT("StepGateFixture Activated")
			: TEXT("StepGateFixture Activated, StepGateFixture Started");
		TestEqual(*(Case + TEXT("the events the questline's and Gated's subscribers heard, in order")), F.Listener->SequenceText(), Heard);
		TestFalse(*(Case + TEXT("the questline is Live")), F.IsLive(TAG_StepGate_Questline));
		TestEqual(*(Case + TEXT("starts in the questline's history")), F.StartsOf(TAG_StepGate_Questline), 0);
		TestEqual(*(Case + TEXT("ENTRY RECORDED events for the questline")), F.AnnouncedStartsOf(TAG_StepGate_Questline), 0);

		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		TestEqual(*(Case + TEXT("the events they had heard once it was started in that game")), F.Listener->SequenceText(),
			Heard + TEXT(", StepGateFixture Activated, StepGateFixture Started, Gated Activated, Gated Started"));
	}
	return true;
}

/**
 * A Step's completion runs its wires one at a time, and events go out in between. If a subscriber to one of them ends the Quest or the
 * questline around the Step, the rest of those wires start no Step or Quest in it, and an exit among them doesn't complete it a second
 * time. FinishingAStepStillPaysWhenItsQuestEnds covers everything else they lead to. If only the Step itself was ended, because it had
 * looped back and was running again, all of its wires still run.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_EndingAQuestFromACompletionInside,
	"SimpleQuest.StepGate.EndingAQuestFromACompletionInsideItStopsItsNextSteps", QuestStepGateTest::Flags)
bool FQuestStepGate_EndingAQuestFromACompletionInside::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::WireExit(F.Inner, TAG_StepGate_Done, TAG_StepGate_Chapter);
		FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested });
		F.Listener->Answers.Add(TEXT("Inner Ended"), [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other); });

		if (!F.CompleteObjective(*this, F.Inner)) return false;
		TestEqual(TEXT("on the Step's COMPLETED: the events everyone's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Inner Ended, Chapter Ended")));
		TestFalse(TEXT("on the Step's COMPLETED: Chapter is Live"), F.IsLive(TAG_StepGate_Chapter));
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, TAG_StepGate_Inner);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Nested, TAG_StepGate_Deep });
		F.Listener->Answers.Add(TEXT("Deep Started"), [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other); });

		if (!F.CompleteObjective(*this, F.Inner)) return false;
		TestEqual(TEXT("on what the Step starts next: the events everyone's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Nested Activated, Nested Started, Deep Activated, Deep Started, Deep Deactivated, Nested Deactivated, Chapter Ended")));
		TestFalse(TEXT("on what the Step starts next: Inner, which the same outcome loops back to, is Live"), F.IsLive(TAG_StepGate_Inner));
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireExit(F.Deep, TAG_StepGate_Done, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::WireExit(F.Deep, TAG_StepGate_Done, TAG_StepGate_Chapter);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Nested });
		F.Listener->Answers.Add(TEXT("Nested Ended"), [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other); });

		if (!F.CompleteObjective(*this, F.Deep)) return false;
		TestEqual(TEXT("on the first of two exits: the events Chapter's and Nested's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Nested Ended, Chapter Ended")));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Source);
		FQuestStepGateTestAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Gated);
		FQuestStepGateTestAccess::WireAnyOutcomeToQuestlineExit(F.Source, TAG_StepGate_Done, TAG_StepGate_Questline);
		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		F.FollowByName({ TAG_StepGate_Questline, TAG_StepGate_Gated });
		F.Listener->Answers.Add(TEXT("Gated Started"), [&F]() { F.Resolve(TAG_StepGate_Questline, TAG_StepGate_Other); });

		if (!F.CompleteObjective(*this, F.Source)) return false;
		TestEqual(TEXT("before the questline's exit: the events the questline's and Gated's subscribers heard, in order"),
			F.Listener->SequenceText(), FString(TEXT("Gated Activated, Gated Started, Gated Deactivated, StepGateFixture Ended")));
	}
	{
		// The Quest was also started again, and its second run isn't this completion's to change.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireOutcomeToDeactivate(F.Inner, TAG_StepGate_Done, TAG_StepGate_Deep);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Inner });
		F.Listener->Answers.Add(TEXT("Inner Ended"), [&F]()
		{
			F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other);
			F.RequestActivation(TAG_StepGate_Chapter);
		});

		if (!F.CompleteObjective(*this, F.Inner)) return false;
		TestTrue(TEXT("ended and started again: Inner is Live in the second run"), F.IsLive(TAG_StepGate_Inner));
		TestTrue(TEXT("ended and started again: Deep, which that outcome deactivates, is Live in the second run"), F.IsLive(TAG_StepGate_Deep));
	}
	{
		// In its second run Inner waits for a Giver, and what it was offered with must not become what the first run's completion carries.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Reward = nullptr;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Other, F.AddUtility(TAG_StepGate_Chapter, Reward));
		FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, TAG_StepGate_Inner);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Inner });
		F.Listener->Answers.Add(TEXT("Inner Ended"), [&F]()
		{
			F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Inner));
			F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other);
			F.RequestActivation(TAG_StepGate_Chapter);
		});

		if (!F.CompleteObjective(*this, F.Inner)) return false;
		if (!TestTrue(TEXT("offered in the second run: Inner waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Inner))) return false;
		F.Resolve(TAG_StepGate_Inner, TAG_StepGate_Other);
		const TArray<FGameplayTag> CameThrough = { TAG_StepGate_Chapter, TAG_StepGate_Inner };
		TestTrue(TEXT("offered in the second run: resolved then, Inner says it came through Chapter only"), Reward->LastOriginChain == CameThrough);
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Source);
		FQuestStepGateTestAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Gated);
		FQuestStepGateTestAccess::WireAnyOutcomeToQuestlineExit(F.Source, TAG_StepGate_Done, TAG_StepGate_Questline);
		F.Register();
		if (!F.StartLive(*this, F.Source)) return false;
		F.FollowByName({ TAG_StepGate_Source });
		F.Listener->Answers.Add(TEXT("Source Started"), [&F]() { F.Deactivate(TAG_StepGate_Source); });

		if (!F.CompleteObjective(*this, F.Source)) return false;
		TestEqual(TEXT("only the Step, running again: the events Source's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Source Ended, Source Activated, Source Started, Source Deactivated")));
		TestTrue(TEXT("only the Step, running again: Gated, which the outcome is also wired to, went Live"), F.IsLive(TAG_StepGate_Gated));
		TestTrue(TEXT("only the Step, running again: the questline, whose exit it is wired to, completed"), F.IsCompleted(TAG_StepGate_Questline));
	}
	return true;
}

/** What is wired to a Step's Deactivated output stops the same way, and so does what a questline's own Deactivated output leads to. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_EndingAQuestFromADeactivationInside,
	"SimpleQuest.StepGate.EndingAQuestFromADeactivationInsideItStopsItsNextSteps", QuestStepGateTest::Flags)
bool FQuestStepGate_EndingAQuestFromADeactivationInside::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Reward = nullptr;
		const FName RewardKey = F.AddUtility(TAG_StepGate_Chapter, Reward);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireDeactivated(F.Inner, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::WireDeactivated(F.Inner, RewardKey);
		// Subscribed before the questline is registered, so this hears DEACTIVATED before the manager does.
		F.ListenByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner });
		F.Listener->Answers.Add(TEXT("Inner Deactivated"), [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done); });
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;

		F.Deactivate(TAG_StepGate_Inner);
		TestEqual(TEXT("on the Step's DEACTIVATED: the events Chapter's and Inner's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Inner Deactivated, Chapter Ended")));
		TestFalse(TEXT("on the Step's DEACTIVATED: Deep, which that leads to, went Live"), F.IsLive(TAG_StepGate_Deep));
		TestEqual(TEXT("on the Step's DEACTIVATED: times the reward on that output was granted"), Reward->TimesActivated, 1);
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireDeactivated(F.Inner, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::WireDeactivated(F.Inner, TAG_StepGate_Inner);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Nested, TAG_StepGate_Deep });
		F.Listener->Answers.Add(TEXT("Deep Started"), [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done); });

		F.Deactivate(TAG_StepGate_Inner);
		TestEqual(TEXT("on what that starts: the events everyone's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Nested Activated, Nested Started, Deep Activated, Deep Started, Deep Deactivated, Nested Deactivated, Chapter Ended")));
		TestFalse(TEXT("on what that starts: Inner, which the same output loops back to, is Live"), F.IsLive(TAG_StepGate_Inner));
	}
	{
		// The Quest was also started again. Deep isn't running when Inner is deactivated, so only its second run can be stopped by mistake.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireDeactivatedToDeactivate(F.Inner, TAG_StepGate_Deep);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.Deactivate(TAG_StepGate_Deep);
		F.FollowByName({ TAG_StepGate_Inner });
		F.Listener->Answers.Add(TEXT("Inner Deactivated"), [&F]()
		{
			F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done);
			F.RequestActivation(TAG_StepGate_Chapter);
		});

		F.Deactivate(TAG_StepGate_Inner);
		TestTrue(TEXT("ended and started again: Deep, which that output deactivates, is Live in the second run"), F.IsLive(TAG_StepGate_Deep));
	}

	// The questline's own Entry node has a Deactivated output too. It stops Gated, so the questline is deactivated, and it starts three things.
	struct FQuestlineCase { const TCHAR* EndedOn; const TCHAR* Heard; };
	for (const FQuestlineCase& Case : {
		FQuestlineCase{ TEXT("StepGateFixture Deactivated"), TEXT("StepGateFixture Deactivated") },
		// Source runs the questline again, so ending that run is heard for the questline a second time.
		FQuestlineCase{ TEXT("Source Started"), TEXT("StepGateFixture Deactivated, Source Activated, Source Started, Source Deactivated, StepGateFixture Deactivated") } })
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::WireEntryDeactivatedToDeactivate(F.Graph.Get(), TAG_StepGate_Gated);
		FQuestStepGateTestAccess::WireEntryDeactivated(F.Graph.Get(), TAG_StepGate_Source);
		FQuestStepGateTestAccess::WireEntryDeactivated(F.Graph.Get(), TAG_StepGate_Chapter);
		UQuestStepGateTestUtility* Reward = nullptr;
		FQuestStepGateTestAccess::WireEntryDeactivated(F.Graph.Get(), F.AddUtility(TAG_StepGate_Questline, Reward));
		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		F.FollowByName({ TAG_StepGate_Questline, TAG_StepGate_Source, TAG_StepGate_Chapter });
		F.Listener->Answers.Add(Case.EndedOn, [&F]() { FQuestStepGateTestAccess::EndQuestlineRun(F.Manager, F.Graph.Get()); });

		F.Deactivate(TAG_StepGate_Questline);
		TestEqual(*FString::Printf(TEXT("the questline's run ended on %s: the events everyone's subscribers heard, in order"), Case.EndedOn),
			F.Listener->SequenceText(), FString(Case.Heard));
		TestEqual(*FString::Printf(TEXT("the questline's run ended on %s: times the reward on its Deactivated output was granted"), Case.EndedOn),
			Reward->TimesActivated, 1);
	}
	{
		// The run was ended and Gated started again, while the questline's Deactivated output was on its way from Source to Gated. As with
		// Deep above, Gated isn't running when that happens.
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Source);
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		FQuestStepGateTestAccess::WireEntryDeactivatedToDeactivate(F.Graph.Get(), TAG_StepGate_Source);
		FQuestStepGateTestAccess::WireEntryDeactivatedToDeactivate(F.Graph.Get(), TAG_StepGate_Gated);
		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		F.Deactivate(TAG_StepGate_Gated);
		F.FollowByName({ TAG_StepGate_Source });
		F.Listener->Answers.Add(TEXT("Source Deactivated"), [&F]()
		{
			FQuestStepGateTestAccess::EndQuestlineRun(F.Manager, F.Graph.Get());
			F.RequestActivation(TAG_StepGate_Gated);
		});

		F.Deactivate(TAG_StepGate_Questline);
		TestTrue(TEXT("the questline's run ended and Gated started again: Gated, which its Deactivated output deactivates, is Live"),
			F.IsLive(TAG_StepGate_Gated));
	}
	return true;
}

/**
 * A utility node publishes too, and passes its activation on afterwards. It starts no Step or Quest then either, whether its own work
 * ended the Quest or something it started did.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_EndingAQuestFromAUtilityNode,
	"SimpleQuest.StepGate.EndingAQuestFromAUtilityNodeStopsItsNextSteps", QuestStepGateTest::Flags)
bool FQuestStepGate_EndingAQuestFromAUtilityNode::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Utility = nullptr;
		const FName UtilityKey = F.AddUtility(TAG_StepGate_Chapter, Utility);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, UtilityKey);
		FQuestStepGateTestAccess::WireForwardExit(Utility, TAG_StepGate_Done, TAG_StepGate_Chapter);
		FQuestStepGateTestAccess::WireForward(Utility, TAG_StepGate_Nested);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested });
		Utility->Work = [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other); };

		if (!F.CompleteObjective(*this, F.Inner)) return false;
		TestEqual(TEXT("by its own work: the events everyone's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Inner Ended, Chapter Ended")));
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Utility = nullptr;
		const FName UtilityKey = F.AddUtility(TAG_StepGate_Chapter, Utility);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, UtilityKey);
		FQuestStepGateTestAccess::WireForward(Utility, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::WireForward(Utility, TAG_StepGate_Inner);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Nested, TAG_StepGate_Deep });
		F.Listener->Answers.Add(TEXT("Deep Started"), [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other); });

		if (!F.CompleteObjective(*this, F.Inner)) return false;
		TestEqual(TEXT("by what it starts: the events everyone's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Nested Activated, Nested Started, Deep Activated, Deep Started, Deep Deactivated, Nested Deactivated, Chapter Ended")));
		TestFalse(TEXT("by what it starts: Inner, the next node it leads to, is Live"), F.IsLive(TAG_StepGate_Inner));
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Utility = nullptr;
		const FName UtilityKey = F.AddUtility(TAG_StepGate_Chapter, Utility);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, UtilityKey);
		FQuestStepGateTestAccess::WireForwardExit(Utility, TAG_StepGate_Done, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::WireForwardToDeactivate(Utility, TAG_StepGate_Deep);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Nested });
		F.Listener->Answers.Add(TEXT("Nested Ended"), [&F]()
		{
			F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other);
			F.RequestActivation(TAG_StepGate_Chapter);
		});

		if (!F.CompleteObjective(*this, F.Inner)) return false;
		TestTrue(TEXT("ended and started again: Deep, which it deactivates, is Live in the second run"), F.IsLive(TAG_StepGate_Deep));
	}
	{
		// An Activation Group passes its activation on when it opens, which can be long after anything activated it. An earlier run of
		// the Quest having ended doesn't stop it; this run ending does.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Utility = nullptr;
		F.AddUtility(TAG_StepGate_Chapter, Utility);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireForward(Utility, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::WireForward(Utility, TAG_StepGate_Inner);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other);
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Nested });
		F.Listener->Answers.Add(TEXT("Nested Started"), [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other); });

		FQuestStepGateTestAccess::Open(F.Manager, Utility);
		TestEqual(TEXT("one that opens later: the events Chapter's and Nested's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Nested Activated, Nested Started, Nested Deactivated, Chapter Ended")));
		TestFalse(TEXT("one that opens later: Inner, the next node it leads to, is Live"), F.IsLive(TAG_StepGate_Inner));
	}
	return true;
}

/**
 * A finished Step's rewards are paid even if the Quest around it ends on that Step's COMPLETED, or while they are being paid. So is
 * everything else its outcome leads to that isn't a Step or a Quest, however long the chain, and it still says which quests it came
 * through. Nothing it leads to starts in the Quest that ended: not directly, not behind a reward, a Prerequisite Gate, or an Activation
 * Group, and not later either. A Hold is the one thing that costs a reward: what it is still keeping back when the Quest ends is gone.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_FinishingAStepStillPays,
	"SimpleQuest.StepGate.FinishingAStepStillPaysWhenItsQuestEnds", QuestStepGateTest::Flags)
bool FQuestStepGate_FinishingAStepStillPays::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const FString EndedOn : { TEXT("the Step's COMPLETED"), TEXT("the first reward") })
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* First = nullptr;
		UQuestStepGateTestUtility* Second = nullptr;
		const FName FirstKey  = F.AddUtility(TAG_StepGate_Chapter, First);
		const FName SecondKey = F.AddUtility(TAG_StepGate_Chapter, Second);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, FirstKey);
		FQuestStepGateTestAccess::WireForward(First, SecondKey);
		FQuestStepGateTestAccess::WireForward(Second, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::WireForwardExit(Second, TAG_StepGate_Done, TAG_StepGate_Chapter);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested });
		const auto ResolveChapter = [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other); };
		if (EndedOn == TEXT("the first reward")) { First->Work = ResolveChapter; }
		else                                     { F.Listener->Answers.Add(TEXT("Inner Ended"), ResolveChapter); }

		if (!TestNotNull(TEXT("Inner's objective"), F.ObjectiveOf(F.Inner))) return false;
		FQuestObjectiveTriggerContext Details;
		Details.CustomTag = TAG_StepGate_DoorOpen;   // any tag will do
		F.ObjectiveOf(F.Inner)->CompleteNow(TAG_StepGate_Done, Details);
		const FString Case = TEXT("on ") + EndedOn + TEXT(": ");
		const TArray<FGameplayTag> CameThrough = { TAG_StepGate_Chapter, TAG_StepGate_Inner };
		TestEqual(*(Case + TEXT("times the first reward was granted")), First->TimesActivated, 1);
		TestTrue(*(Case + TEXT("the first reward says it came through Chapter and Inner")), First->LastOriginChain == CameThrough);
		TestEqual(*(Case + TEXT("times the reward after it was granted")), Second->TimesActivated, 1);
		TestTrue(*(Case + TEXT("the reward after it says the same")), Second->LastOriginChain == CameThrough);
		TestTrue(*(Case + TEXT("the reward after it got the custom tag the objective completed with")),
			Second->LastCustomTag == TAG_StepGate_DoorOpen);
		TestEqual(*(Case + TEXT("the events everyone's subscribers heard, in order")), F.Listener->SequenceText(),
			FString(TEXT("Inner Ended, Chapter Ended")));
	}
	for (const bool bDoorOpen : { true, false })
	{
		// One frame later, the gate would have been waiting when Chapter ended, and stopped waiting then.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestGate* Gate = nullptr;
		UQuestStepGateTestUtility* Reward = nullptr;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Chapter, Gate));
		FQuestStepGateTestAccess::Prerequisites(Gate).AddFactLeaf(TAG_StepGate_DoorOpen);
		FQuestStepGateTestAccess::WireForward(Gate, F.AddUtility(TAG_StepGate_Chapter, Reward));
		FQuestStepGateTestAccess::WireForward(Gate, TAG_StepGate_Nested);
		F.Register();
		if (bDoorOpen) { F.WorldState->AddFact(TAG_StepGate_DoorOpen); }
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Inner });
		F.Listener->Answers.Add(TEXT("Inner Ended"), [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other); });

		if (!F.CompleteObjective(*this, F.Inner)) return false;
		if (!bDoorOpen) { F.WorldState->AddFact(TAG_StepGate_DoorOpen); }
		const FString Case = bDoorOpen ? TEXT("a gate that is open: ") : TEXT("a gate that opens later: ");
		TestEqual(*(Case + TEXT("times the reward behind it was granted")), Reward->TimesActivated, bDoorOpen ? 1 : 0);
		TestFalse(*(Case + TEXT("Nested, which is behind it too, is Live")), F.IsLive(TAG_StepGate_Nested));
	}
	{
		// This one was waiting while Chapter ran, and the first thing it leads to ends Chapter.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestGate* Gate = nullptr;
		UQuestStepGateTestUtility* Reward = nullptr;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Chapter, Gate));
		FQuestStepGateTestAccess::Prerequisites(Gate).AddFactLeaf(TAG_StepGate_DoorOpen);
		FQuestStepGateTestAccess::WireForward(Gate, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::WireForward(Gate, F.AddUtility(TAG_StepGate_Chapter, Reward));
		F.Register();
		if (!F.StartLive(*this, F.Chapter) || !F.CompleteObjective(*this, F.Inner)) return false;
		F.FollowByName({ TAG_StepGate_Deep });
		F.Listener->Answers.Add(TEXT("Deep Started"), [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other); });

		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		const TArray<FGameplayTag> CameThrough = { TAG_StepGate_Chapter, TAG_StepGate_Inner };
		TestEqual(TEXT("a gate that was waiting: times the reward behind it was granted"), Reward->TimesActivated, 1);
		TestTrue(TEXT("a gate that was waiting: that reward says it came through Chapter and Inner"), Reward->LastOriginChain == CameThrough);
	}
	{
		// An Activation Group carries the activation to wherever its other half is. Out there it can start things. In Chapter it can't.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestGroupSetter* Setter = nullptr;
		UQuestStepGateTestGroupListener* InChapter = nullptr;
		UQuestStepGateTestGroupListener* Outside = nullptr;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Chapter, Setter));
		F.AddUtility(TAG_StepGate_Chapter, InChapter);
		F.AddUtility(TAG_StepGate_Questline, Outside);
		FQuestStepGateTestAccess::SetGroup(Setter, TAG_StepGate_DoorOpen);
		FQuestStepGateTestAccess::SetGroup(InChapter, TAG_StepGate_DoorOpen);
		FQuestStepGateTestAccess::SetGroup(Outside, TAG_StepGate_DoorOpen);
		FQuestStepGateTestAccess::WireForward(InChapter, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::WireForward(Outside, TAG_StepGate_Source);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Inner });
		F.Listener->Answers.Add(TEXT("Inner Ended"), [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other); });

		if (!F.CompleteObjective(*this, F.Inner)) return false;
		TestFalse(TEXT("an Activation Group: Nested, which its half in Chapter leads to, is Live"), F.IsLive(TAG_StepGate_Nested));
		TestTrue(TEXT("an Activation Group: Source, which its half outside Chapter leads to, went Live"), F.IsLive(TAG_StepGate_Source));
	}
	for (const bool bWireToo : { false, true })
	{
		for (const FString EndedOn : { TEXT("the Step's COMPLETED"), TEXT("a later call"), TEXT("the reward") })
		{
			// A hold on the Step keeps what its outcome leads to waiting. Releasing it pays, unless Chapter was resolved in the meantime.
			FChapterFixture F;
			if (!F.Build(*this)) return false;
			UQuestStepGateTestUtility* Reward = nullptr;
			FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
			FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
			FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Chapter, Reward));
			if (bWireToo) { FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, TAG_StepGate_Nested); }
			else          { FQuestStepGateTestAccess::WireForward(Reward, TAG_StepGate_Nested); }
			F.Register();
			if (!F.StartLive(*this, F.Chapter)) return false;
			F.FollowByName({ TAG_StepGate_Inner });
			const auto ResolveChapter = [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other); };
			const bool bEndedByTheReward = EndedOn == TEXT("the reward");
			if (bEndedByTheReward)                             { Reward->Work = ResolveChapter; }
			else if (EndedOn == TEXT("the Step's COMPLETED")) { F.Listener->Answers.Add(TEXT("Inner Ended"), ResolveChapter); }

			const FQuestAdvancementHold Hold = FQuestStepGateTestAccess::Hold(F.Manager, TAG_StepGate_Inner);
			if (!F.CompleteObjective(*this, F.Inner)) return false;
			if (EndedOn == TEXT("a later call")) { ResolveChapter(); }
			const FString Case = FString::Printf(TEXT("held, ended on %s, Nested wired %s: "), *EndedOn,
				bWireToo ? TEXT("after the reward") : TEXT("to it"));
			TestEqual(*(Case + TEXT("times the reward was granted before the hold was released")), Reward->TimesActivated, 0);
			FQuestStepGateTestAccess::Release(F.Manager, Hold);
			TestEqual(*(Case + TEXT("times the reward was granted once it was released")), Reward->TimesActivated, bEndedByTheReward ? 1 : 0);
			TestFalse(*(Case + TEXT("Nested is Live")), F.IsLive(TAG_StepGate_Nested));
		}
	}
	for (const bool bHeld : { false, true })
	{
		// Inner's cleanup, which runs because Chapter is being ended, finishes the other Step that was running in it.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Reward = nullptr;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireOutcome(F.Deep, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Nested, Reward));
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.ObjectiveOf(F.Inner)->WhenInterrupted = [&F, this]() { F.CompleteObjective(*this, F.Deep); };

		FQuestAdvancementHold Hold;
		if (bHeld) { Hold = FQuestStepGateTestAccess::Hold(F.Manager, TAG_StepGate_Deep); }
		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other);
		if (bHeld) { FQuestStepGateTestAccess::Release(F.Manager, Hold); }
		const FString Case = bHeld ? TEXT("finished while Chapter was being ended, held: ") : TEXT("finished while Chapter was being ended: ");
		TestTrue(*(Case + TEXT("Deep completed")), F.IsCompleted(TAG_StepGate_Deep));
		TestEqual(*(Case + TEXT("times Deep's reward was granted")), Reward->TimesActivated, bHeld ? 0 : 1);
	}
	return true;
}

/**
 * Starting a new game from inside an event leaves the old game behind. Whatever was under way there writes nothing into the new one,
 * starts nothing in it, and grants nothing in it, rewards included. Loading a save goes the same way.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_NothingCarriesOver,
	"SimpleQuest.StepGate.NothingCarriesOverIntoANewGame", QuestStepGateTest::Flags)
bool FQuestStepGate_NothingCarriesOver::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const FString StartedOn : { TEXT("the Step's RESOLUTION RECORDED"), TEXT("the Step's COMPLETED"), TEXT("its first reward") })
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* First = nullptr;
		UQuestStepGateTestUtility* Second = nullptr;
		const FName FirstKey  = F.AddUtility(TAG_StepGate_Questline, First);
		const FName SecondKey = F.AddUtility(TAG_StepGate_Questline, Second);
		FQuestStepGateTestAccess::WireOutcome(F.Source, TAG_StepGate_Done, FirstKey);
		FQuestStepGateTestAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Gated);
		FQuestStepGateTestAccess::WireForward(First, SecondKey);
		F.Register();
		if (!F.StartLive(*this, F.Source)) return false;
		F.FollowByName({ TAG_StepGate_Source });
		F.Signals->SubscribeMessage<FQuestResolutionRecordedEvent>(TAG_StepGate_Source, F.Listener.Get(),
			&UQuestStepGateTestListener::OnNamedResolutionRecorded, FSignalRoutingDefaults::ExactOnly);
		const auto NewGame = [&F]() { FQuestStepGateTestAccess::StartANewGame(F.Manager); };
		const bool bOnTheReward = StartedOn == TEXT("its first reward");
		const bool bOnTheRecord = StartedOn == TEXT("the Step's RESOLUTION RECORDED");
		if (bOnTheReward) { First->Work = NewGame; }
		else              { F.Listener->Answers.Add(bOnTheRecord ? TEXT("Source Recorded") : TEXT("Source Ended"), NewGame); }

		if (!F.CompleteObjective(*this, F.Source)) return false;
		const FString Case = TEXT("on ") + StartedOn + TEXT(": ");
		TestEqual(*(Case + TEXT("the events Source's subscribers heard, in order")), F.Listener->SequenceText(),
			bOnTheRecord ? FString(TEXT("Source Recorded")) : FString(TEXT("Source Recorded, Source Ended")));
		TestEqual(*(Case + TEXT("times its first reward was granted")), First->TimesActivated, bOnTheReward ? 1 : 0);
		TestEqual(*(Case + TEXT("times the reward after it was granted")), Second->TimesActivated, 0);
		TestFalse(*(Case + TEXT("Gated, which that outcome is also wired to, is Live in the new game")), F.IsLive(TAG_StepGate_Gated));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestReward* Reward = NewObject<UQuestStepGateTestReward>(F.Graph.Get());
		FQuestStepGateTestAccess::AddQuestlineReward(F.Graph.Get(), TAG_StepGate_Done, Reward);
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Source);
		FQuestStepGateTestAccess::WireQuestlineExit(F.Source, TAG_StepGate_Done, TAG_StepGate_Questline);
		F.FollowByName({ TAG_StepGate_Questline });
		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		if (!F.CompleteObjective(*this, F.Source)) return false;
		TestEqual(TEXT("the questline's own reward: times it was granted when the questline completed"), Reward->TimesGranted(), 1);

		FQuestStepGateTestAccess::StartANewGame(F.Manager);
		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		F.Listener->Answers.Add(TEXT("StepGateFixture Ended"), [&F]() { FQuestStepGateTestAccess::StartANewGame(F.Manager); });
		if (!F.CompleteObjective(*this, F.Source)) return false;
		TestEqual(TEXT("the questline's own reward: times it had been granted once its next COMPLETED started a new game"), Reward->TimesGranted(), 1);
	}
	{
		// Resolve Quest ends what is inside first, and that runs an objective's cleanup.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::WireOutcome(F.Chapter, TAG_StepGate_Done, TAG_StepGate_Source);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Chapter });
		F.ObjectiveOf(F.Inner)->WhenInterrupted = [&F]() { FQuestStepGateTestAccess::StartANewGame(F.Manager); };

		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done);
		TestEqual(TEXT("while Resolve Quest ends what is inside: COMPLETED events for Chapter"), F.Listener->Completions.Num(), 0);
		TestFalse(TEXT("while Resolve Quest ends what is inside: Chapter counts as completed in the new game"), F.IsCompleted(TAG_StepGate_Chapter));
		TestFalse(TEXT("while Resolve Quest ends what is inside: Source, which the outcome is wired to, is Live in the new game"),
			F.IsLive(TAG_StepGate_Source));
	}
	for (const bool bNewGame : { true, false })
	{
		// The same for a questline that was started on its own. Ending its run from there leaves nothing to complete either.
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Source);
		F.FollowByName({ TAG_StepGate_Questline });
		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		if (!TestNotNull(TEXT("Source's objective once the questline starts"), F.ObjectiveOf(F.Source))) return false;
		F.ObjectiveOf(F.Source)->WhenInterrupted = [&F, bNewGame]()
		{
			if (bNewGame) { FQuestStepGateTestAccess::StartANewGame(F.Manager); }
			else          { FQuestStepGateTestAccess::EndQuestlineRun(F.Manager, F.Graph.Get()); }
		};

		const int32 WarningsBefore = ExecutionInfo.GetWarningTotal();
		F.Resolve(TAG_StepGate_Questline, TAG_StepGate_Done);
		const FString Case = FString(TEXT("while Resolve Quest ends a questline, ")) + (bNewGame ? TEXT("a new game: ") : TEXT("its run ended: "));
		TestEqual(*(Case + TEXT("the events the questline's subscribers heard, in order")), F.Listener->SequenceText(),
			bNewGame ? FString(TEXT("StepGateFixture Activated, StepGateFixture Started"))
				: FString(TEXT("StepGateFixture Activated, StepGateFixture Started, StepGateFixture Deactivated")));

		// Source is still being ended when its run is, so the run finds it Live. That is nothing to warn about.
		TestEqual(*(Case + TEXT("Warnings logged")), ExecutionInfo.GetWarningTotal() - WarningsBefore, 0);
	}
	{
		// And that can finish another Step. Its reward is due when a Quest ends, but not in a new game.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Reward = nullptr;
		FQuestStepGateTestAccess::WireOutcome(F.Deep, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Nested, Reward));
		F.Register();
		if (!F.StartLive(*this, F.Inner) || !F.StartLive(*this, F.Deep)) return false;
		F.ObjectiveOf(F.Inner)->WhenInterrupted = [&F, this]() { F.CompleteObjective(*this, F.Deep); };

		FQuestStepGateTestAccess::StartANewGame(F.Manager);
		TestEqual(TEXT("while the old game is ended: times the reward was granted for a Step that finished then"), Reward->TimesActivated, 0);
	}
	{
		// The questline that a Linked Questline places completes before the Linked Questline does.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::MakeLinkedQuestline(F.Chapter, TAG_StepGate_Linked);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::WireOutcome(F.Chapter, TAG_StepGate_Done, TAG_StepGate_Source);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Chapter });
		F.Signals->SubscribeMessage<FQuestResolutionRecordedEvent>(TAG_StepGate_Linked, F.Listener.Get(),
			&UQuestStepGateTestListener::OnNamedResolutionRecorded, FSignalRoutingDefaults::ExactOnly);
		F.Listener->Answers.Add(TEXT("StepGateLinked Recorded"), [&F]() { FQuestStepGateTestAccess::StartANewGame(F.Manager); });

		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done);
		TestEqual(TEXT("as a linked questline completes: the events Chapter's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("StepGateLinked Recorded")));
		TestFalse(TEXT("as a linked questline completes: that questline counts as completed in the new game"), F.IsCompleted(TAG_StepGate_Linked));
		TestFalse(TEXT("as a linked questline completes: Source, which the outcome is wired to, is Live in the new game"),
			F.IsLive(TAG_StepGate_Source));
	}
	return true;
}

/**
 * A questline asset and its nodes stay loaded between two play sessions in the editor. The second session starts counting what it ends from
 * zero again, and must not take what the first one ended for something it just ended itself.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_NextSession,
	"SimpleQuest.StepGate.WhatOneSessionEndedStaysOutOfTheNext", QuestStepGateTest::Flags)
bool FQuestStepGate_NextSession::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	TStrongObjectPtr<UQuestlineGraph> Graph;
	UQuestStep* Source = nullptr;
	UQuestStep* Gated = nullptr;
	{
		FFixture First;
		if (!First.Build(*this)) return false;
		FQuestStepGateTestAccess::WireOutcome(First.Source, TAG_StepGate_Done, TAG_StepGate_Gated);
		First.Register();
		for (int32 Run = 0; Run < 3; ++Run)
		{
			if (!First.StartLive(*this, First.Source)) return false;
			FQuestStepGateTestAccess::EndQuestlineRun(First.Manager, First.Graph.Get());
		}
		Graph = First.Graph;
		Source = First.Source;
		Gated = First.Gated;
	}

	FFixture Second;
	if (!Second.Build(*this)) return false;
	Second.Graph = Graph;
	Second.Source = Source;
	Second.Gated = Gated;
	Second.Register();
	if (!Second.StartLive(*this, Second.Source) || !Second.CompleteObjective(*this, Second.Source)) return false;
	TestTrue(TEXT("Gated, which Source's outcome is wired to, went Live in the second session"), Second.IsLive(TAG_StepGate_Gated));
	return true;
}

/**
 * An objective does its cleanup when it finishes, just before its Step completes. If that cleanup ends the Step, or the Quest around it,
 * there is nothing left for the objective's own completion to do. Resolve Quest's outcome is the one that counts.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_EndingAStepFromItsFinishedObjective,
	"SimpleQuest.StepGate.EndingAStepFromItsFinishedObjectiveReplacesItsCompletion", QuestStepGateTest::Flags)
bool FQuestStepGate_EndingAStepFromItsFinishedObjective::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Gated);
		F.Register();
		if (!F.StartLive(*this, F.Source)) return false;
		F.FollowByName({ TAG_StepGate_Source });
		F.ObjectiveOf(F.Source)->WhenCompleted = [&F]() { F.Resolve(TAG_StepGate_Source, TAG_StepGate_Other); };

		if (!F.CompleteObjective(*this, F.Source)) return false;
		if (TestEqual(TEXT("resolves its Step: COMPLETED events for Source"), F.Listener->Completions.Num(), 1))
		{
			TestTrue(TEXT("resolves its Step: COMPLETED carries the outcome given to Resolve Quest"),
				F.Listener->Completions[0].OutcomeTag == TAG_StepGate_Other);
		}
		TestFalse(TEXT("resolves its Step: Gated, which the objective's own outcome is wired to, went Live"), F.IsLive(TAG_StepGate_Gated));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		if (!F.StartLive(*this, F.Source)) return false;
		F.FollowByName({ TAG_StepGate_Source });
		F.ObjectiveOf(F.Source)->WhenCompleted = [&F]() { F.Deactivate(TAG_StepGate_Source); };

		if (!F.CompleteObjective(*this, F.Source)) return false;
		TestEqual(TEXT("deactivates its Step: the events Source's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Source Deactivated")));
		TestFalse(TEXT("deactivates its Step: Source completed"), F.IsCompleted(TAG_StepGate_Source));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Source).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		if (!F.StartLive(*this, F.Source)) return false;
		F.FollowByName({ TAG_StepGate_Source });
		F.ObjectiveOf(F.Source)->WhenCompleted = [&F]() { F.Resolve(TAG_StepGate_Source, TAG_StepGate_Other); };

		if (!F.CompleteObjective(*this, F.Source)) return false;
		TestEqual(TEXT("resolves its Step, door closed: COMPLETED events for Source"), F.Listener->Completions.Num(), 0);
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		if (TestEqual(TEXT("resolves its Step, door closed: COMPLETED events for Source once it opened"), F.Listener->Completions.Num(), 1))
		{
			TestTrue(TEXT("resolves its Step, door closed: COMPLETED carries the outcome given to Resolve Quest"),
				F.Listener->Completions[0].OutcomeTag == TAG_StepGate_Other);
		}
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::WireExit(F.Inner, TAG_StepGate_Done, TAG_StepGate_Chapter);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner });
		F.ObjectiveOf(F.Inner)->WhenCompleted = [&F]() { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other); };

		if (!F.CompleteObjective(*this, F.Inner)) return false;
		TestEqual(TEXT("resolves the Quest around it: the events Chapter's and Inner's subscribers heard, in order"),
			F.Listener->SequenceText(), FString(TEXT("Inner Deactivated, Chapter Ended")));
	}
	return true;
}

/**
 * A call has done its work by the time it returns, inside an event as much as outside one. So the next line of the same handler sees the
 * result, and a trigger it fires or a fact it adds there comes after the call.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_CallsActAtOnce,
	"SimpleQuest.StepGate.ACallHasDoneItsWorkByTheTimeItReturns", QuestStepGateTest::Flags)
bool FQuestStepGate_CallsActAtOnce::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const bool bInsideAnEvent : { false, true })
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		if (!F.StartLive(*this, F.Source)) return false;
		F.FollowByName({ TAG_StepGate_Source });
		const FString Case = bInsideAnEvent ? TEXT("from Source's COMPLETED, ") : TEXT("from outside, ");
		bool bRan = false;
		const auto Handler = [this, &F, &Case, &bRan]()
		{
			bRan = true;
			F.RequestActivation(TAG_StepGate_Gated);
			TestTrue(*(Case + TEXT("right after Activate Quest: Gated is Live")), F.IsLive(TAG_StepGate_Gated));

			F.Block(TAG_StepGate_Gated);
			TestTrue(*(Case + TEXT("right after Set Quest Blocked: Gated is Blocked")), F.IsBlocked(TAG_StepGate_Gated));
			F.FireTrigger(TAG_StepGate_Gated);
			const UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
			if (TestNotNull(*(Case + TEXT("Gated's objective")), Objective))
			{
				TestEqual(*(Case + TEXT("right after Set Quest Blocked: trigger fires that got past the block")), Objective->FiresReceived, 0);
			}

			F.Deactivate(TAG_StepGate_Gated);
			TestFalse(*(Case + TEXT("right after Deactivate Quest: Gated is Live")), F.IsLive(TAG_StepGate_Gated));

			F.ClearBlock(TAG_StepGate_Gated);
			F.RequestActivation(TAG_StepGate_Gated);
			F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
			TestTrue(*(Case + TEXT("right after Resolve Quest: Gated is completed")), F.IsCompleted(TAG_StepGate_Gated));

			FQuestStepGateTestAccess::StartANewGame(F.Manager);
			TestFalse(*(Case + TEXT("right after Reset Quest State: Gated is completed")), F.IsCompleted(TAG_StepGate_Gated));
			F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		};
		if (bInsideAnEvent) { F.Listener->Answers.Add(TEXT("Source Ended"), Handler); }
		if (!F.CompleteObjective(*this, F.Source)) return false;
		if (!bInsideAnEvent) { Handler(); }

		TestTrue(*(Case + TEXT("the calls were made")), bRan);
		TestTrue(*(Case + TEXT("a fact added right after Reset Quest State is still there")), F.WorldState->HasFact(TAG_StepGate_DoorOpen));
	}
	return true;
}

/**
 * Force Forward Activation goes through a hold on the quest it completes: what comes next starts at once, whether the hold was there before
 * the call or a subscriber to COMPLETED placed it. The hold stays on, and holds back everything else as before: what happens after that,
 * the wires of a Quest that completes as a result, and the quest's own next completion if that one isn't forced.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ForceGoesThroughAHold,
	"SimpleQuest.StepGate.ForceForwardActivationGoesThroughAHoldOnThatQuest", QuestStepGateTest::Flags)
bool FQuestStepGate_ForceGoesThroughAHold::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const bool bForced : { true, false })
	{
		for (const bool bHeldOnCompleted : { false, true })
		{
			for (const bool bHoldsAll : { false, true })
			{
				FChapterFixture F;
				if (!F.Build(*this)) return false;
				UQuestStepGateTestUtility* Reward = nullptr;
				FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
				FQuestStepGateTestAccess::WireOutcome(F.Chapter, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Questline, Reward));
				FQuestStepGateTestAccess::WireOutcome(F.Chapter, TAG_StepGate_Done, TAG_StepGate_Source);
				FQuestStepGateTestAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Gated);
				F.Register();
				if (!F.StartLive(*this, F.Chapter)) return false;
				F.FollowByName({ TAG_StepGate_Chapter });

				FQuestAdvancementHold Hold;
				const FGameplayTag HeldTag = bHoldsAll ? TAG_StepGate_Questline : TAG_StepGate_Chapter;
				const auto PlaceHold = [&F, &Hold, HeldTag]() { Hold = FQuestStepGateTestAccess::Hold(F.Manager, HeldTag); };
				if (bHeldOnCompleted) { F.Listener->Answers.Add(TEXT("Chapter Ended"), PlaceHold); }
				else                  { PlaceHold(); }

				F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done, bForced);
				const FString Case = FString::Printf(TEXT("%s, %s held %s: "), bForced ? TEXT("forced") : TEXT("not forced"),
					bHoldsAll ? TEXT("the questline") : TEXT("Chapter"), bHeldOnCompleted ? TEXT("on its COMPLETED") : TEXT("before the call"));
				TestTrue(*(Case + TEXT("Chapter completed")), F.IsCompleted(TAG_StepGate_Chapter));
				TestTrue(*(Case + TEXT("Chapter is still on hold")), FQuestStepGateTestAccess::IsHeld(F.Manager, TAG_StepGate_Chapter));
				TestEqual(*(Case + TEXT("times the reward it leads to was granted before the release")), Reward->TimesActivated, bForced ? 1 : 0);
				const bool bSourceIsLive = F.IsLive(TAG_StepGate_Source);
				TestTrue(*(Case + (bForced ? TEXT("Source, which it leads to, started before the release")
					: TEXT("Source, which it leads to, waited for the release"))), bSourceIsLive == bForced);
				if (bForced && bSourceIsLive)
				{
					if (!F.CompleteObjective(*this, F.Source)) return false;
					TestTrue(*(Case + (bHoldsAll ? TEXT("Gated, which Source leads to, waited for the release")
						: TEXT("Gated, which Source leads to, started before the release"))), F.IsLive(TAG_StepGate_Gated) != bHoldsAll);
				}

				FQuestStepGateTestAccess::Release(F.Manager, Hold);
				TestEqual(*(Case + TEXT("times the reward was granted once it was released")), Reward->TimesActivated, 1);
				TestTrue(*(Case + TEXT("the next Step is Live once it was released")), F.IsLive(bForced ? TAG_StepGate_Gated : TAG_StepGate_Source));
			}
		}
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Gated);
		F.Register();
		if (!F.StartLive(*this, F.Source)) return false;
		FQuestStepGateTestAccess::Hold(F.Manager, TAG_StepGate_Source);

		F.Resolve(TAG_StepGate_Source, TAG_StepGate_Done, true);
		TestTrue(TEXT("a Step: Gated, which it leads to, is Live before the release"), F.IsLive(TAG_StepGate_Gated));
	}
	{
		// Inner is what is forced. Chapter only completes because Inner reached its exit, so the hold on Chapter still counts.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::WireExit(F.Inner, TAG_StepGate_Done, TAG_StepGate_Chapter);
		FQuestStepGateTestAccess::WireOutcome(F.Chapter, TAG_StepGate_Done, TAG_StepGate_Source);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;

		const FQuestAdvancementHold Hold = FQuestStepGateTestAccess::Hold(F.Manager, TAG_StepGate_Chapter);
		F.Resolve(TAG_StepGate_Inner, TAG_StepGate_Done, true);
		TestTrue(TEXT("forced from inside: Chapter completed"), F.IsCompleted(TAG_StepGate_Chapter));
		TestFalse(TEXT("forced from inside: Source, which Chapter leads to, is Live before the release"), F.IsLive(TAG_StepGate_Source));
		FQuestStepGateTestAccess::Release(F.Manager, Hold);
		TestTrue(TEXT("forced from inside: Source is Live once it was released"), F.IsLive(TAG_StepGate_Source));
	}
	for (const bool bOnItsOwn : { false, true })
	{
		// Chapter runs twice under one hold. The second time it completes unforced, by Resolve Quest or on its own through Inner's exit.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Reward = nullptr;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::WireExit(F.Inner, TAG_StepGate_Done, TAG_StepGate_Chapter);
		FQuestStepGateTestAccess::WireOutcome(F.Chapter, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Questline, Reward));
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;

		const FQuestAdvancementHold Hold = FQuestStepGateTestAccess::Hold(F.Manager, TAG_StepGate_Chapter);
		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done, true);
		if (!F.StartLive(*this, F.Chapter)) return false;
		if (!bOnItsOwn) { F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done); }
		else if (!F.CompleteObjective(*this, F.Inner)) return false;

		const FString Case = bOnItsOwn ? TEXT("forced, then completed on its own: ") : TEXT("forced, then resolved without it: ");
		TestEqual(*(Case + TEXT("times the reward was granted before the release")), Reward->TimesActivated, 1);
		FQuestStepGateTestAccess::Release(F.Manager, Hold);
		TestEqual(*(Case + TEXT("times the reward was granted once it was released")), Reward->TimesActivated, 2);
	}
	{
		// What a hold was keeping back inside Chapter is gone once Chapter is resolved, forced or not.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Reward = nullptr;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Chapter, Reward));
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;

		const FQuestAdvancementHold Hold = FQuestStepGateTestAccess::Hold(F.Manager, TAG_StepGate_Inner);
		if (!F.CompleteObjective(*this, F.Inner)) return false;
		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Other, true);
		FQuestStepGateTestAccess::Release(F.Manager, Hold);
		TestEqual(TEXT("held inside: times the reward was granted once it was released"), Reward->TimesActivated, 0);
	}
	return true;
}

/**
 * Resolve Quest on a Step that nothing has activated yet keeps the outcome. Whatever activates the Step later completes it with that
 * outcome at once: ACTIVATED, then COMPLETED, and what the outcome is wired to starts. The Step never starts, and gets no objective. The
 * outcome is used once.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_StoredOutcomeCompletesAStep,
	"SimpleQuest.StepGate.ResolveQuestKeepsAnOutcomeUntilAStepIsActivated", QuestStepGateTest::Flags)
bool FQuestStepGate_StoredOutcomeCompletesAStep::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Source);
	F.Register();
	F.ListenToTheOffer();

	FQuestEventPayload Details;
	Details.CustomTag = TAG_StepGate_Other;
	F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Other);
	F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done, false, Details);   // takes the place of the one before it
	TestEqual(TEXT("events Gated's subscribers heard before anything activated it"), F.Listener->Sequence.Num(), 0);
	TestFalse(TEXT("Gated completed before anything activated it"), F.IsCompleted(TAG_StepGate_Gated));
	TestFalse(TEXT("Source went Live before anything activated Gated"), F.IsLive(TAG_StepGate_Source));

	F.RequestActivation(TAG_StepGate_Gated);
	TestEqual(TEXT("the events Gated's subscribers heard once it was activated, in order"), F.Listener->SequenceText(),
		FString(TEXT("Activated, Ended")));
	TestTrue(TEXT("Gated completed with the outcome of the later call"), F.QuestState->HasResolvedWith(TAG_StepGate_Gated, TAG_StepGate_Done));
	TestFalse(TEXT("Gated completed with the outcome of the earlier call"), F.QuestState->HasResolvedWith(TAG_StepGate_Gated, TAG_StepGate_Other));
	TestFalse(TEXT("Gated is Live after it completed"), F.IsLive(TAG_StepGate_Gated));
	TestNull(TEXT("an objective for Gated, which never started"), F.LiveObjective(F.Gated));
	TestEqual(TEXT("activations in Gated's history"), F.StartsOf(TAG_StepGate_Gated), 1);
	TestTrue(TEXT("Source, which the outcome is wired to, went Live"), F.IsLive(TAG_StepGate_Source));
	TestTrue(TEXT("Source was started with the custom tag that Resolve Quest passed"),
		F.Received(F.Source).IncomingParams.CustomTag == TAG_StepGate_Other);

	if (!F.StartLive(*this, F.Gated)) return false;
	TestEqual(TEXT("COMPLETED events for Gated after it was activated a second time"), F.Listener->Completions.Num(), 1);
	TestNotNull(TEXT("an objective for Gated the second time"), F.LiveObjective(F.Gated));
	return true;
}

/**
 * Prerequisites, a Block, and a hold each keep a stored outcome waiting, as they do any other completion. A Giver doesn't: with an outcome
 * already decided there is nothing to offer.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_StoredOutcomeWaits,
	"SimpleQuest.StepGate.AStoredOutcomeWaitsForWhateverHoldsTheQuest", QuestStepGateTest::Flags)
bool FQuestStepGate_StoredOutcomeWaits::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const bool bHasGiver : { false, true })
	{
		const FString Who = bHasGiver ? TEXT("with a Giver, ") : TEXT("no Giver, ");
		{
			FFixture F;
			if (!F.Build(*this)) return false;
			FQuestStepGateTestAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Source);
			F.Register();
			F.ListenToTheOffer();
			F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
			if (bHasGiver) { F.Offer(TAG_StepGate_Gated); } else { F.RequestActivation(TAG_StepGate_Gated); }
			TestEqual(*(Who + TEXT("nothing in the way: the events Gated's subscribers heard, in order")), F.Listener->SequenceText(),
				FString(TEXT("Activated, Ended")));
			TestTrue(*(Who + TEXT("nothing in the way: Source went Live")), F.IsLive(TAG_StepGate_Source));
		}
		{
			FFixture F;
			if (!F.Build(*this)) return false;
			FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
			F.Register();
			F.ListenToTheOffer();
			F.Signals->SubscribeMessage<FQuestEntryRecordedEvent>(TAG_StepGate_Gated, F.Listener.Get(), &UQuestStepGateTestListener::OnEntryRecorded);
			F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
			if (bHasGiver) { F.Offer(TAG_StepGate_Gated); } else { F.RequestActivation(TAG_StepGate_Gated); }
			const FString Case = Who + TEXT("prerequisite unmet: ");
			TestFalse(*(Case + TEXT("Gated completed before the door was open")), F.IsCompleted(TAG_StepGate_Gated));
			TestTrue(*(Case + TEXT("Gated's completion waits")), F.IsHolding(TAG_StepGate_Gated));
			TestNull(*(Case + TEXT("an objective for Gated, whose outcome is already decided")), F.LiveObjective(F.Gated));

			F.WorldState->AddFact(TAG_StepGate_DoorOpen);
			TestTrue(*(Case + TEXT("Gated completed once the door was open")), F.IsCompleted(TAG_StepGate_Gated));
			TestEqual(*(Case + TEXT("the events Gated's subscribers heard, in order")), F.Listener->SequenceText(),
				FString(bHasGiver ? TEXT("Activated, Enabled, Ended") : TEXT("Activated, Started, Ended")));
			TestEqual(*(Case + TEXT("activations in Gated's history")), F.StartsOf(TAG_StepGate_Gated), 1);
			TestEqual(*(Case + TEXT("ENTRY RECORDED events for Gated")), F.AnnouncedStartsOf(TAG_StepGate_Gated), 1);
		}
		{
			// Without a Giver the Block turns the activation away. With one it turns away the give, so Gated is offered, and completes when
			// the Block is cleared.
			FFixture F;
			if (!F.Build(*this)) return false;
			F.Register();
			F.ListenToTheOffer();
			F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
			F.Block(TAG_StepGate_Gated);
			if (bHasGiver) { F.Offer(TAG_StepGate_Gated); } else { F.RequestActivation(TAG_StepGate_Gated); }
			const FString Case = Who + TEXT("Blocked: ");
			TestFalse(*(Case + TEXT("Gated completed while it was Blocked")), F.IsCompleted(TAG_StepGate_Gated));

			F.ClearBlock(TAG_StepGate_Gated);
			TestEqual(*(Case + TEXT("Gated completed when the Block was cleared, if it was offered")), F.IsCompleted(TAG_StepGate_Gated), bHasGiver);
			if (!bHasGiver) { F.RequestActivation(TAG_StepGate_Gated); }
			TestEqual(*(Case + TEXT("the events Gated's subscribers heard, in order")), F.Listener->SequenceText(), FString(bHasGiver
				? TEXT("Blocked, Activated, Unblocked, Enabled, Ended") : TEXT("Blocked, ActivationFailed, Unblocked, Activated, Ended")));
		}
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Gated);
		F.Register();
		F.ListenToTheOffer();
		if (!F.StartLive(*this, F.Source)) return false;
		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		const FQuestAdvancementHold Hold = FQuestStepGateTestAccess::Hold(F.Manager, TAG_StepGate_Source);
		if (!F.CompleteObjective(*this, F.Source)) return false;
		TestEqual(TEXT("held: events Gated's subscribers heard before the release"), F.Listener->Sequence.Num(), 0);

		FQuestStepGateTestAccess::Release(F.Manager, Hold);
		TestEqual(TEXT("held: the events Gated's subscribers heard once it was released, in order"), F.Listener->SequenceText(),
			FString(TEXT("Activated, Ended")));
	}
	{
		// A Quest with a prerequisite isn't activated until it is met.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Chapter).AddFactLeaf(TAG_StepGate_DoorOpen);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner });
		F.RequestActivation(TAG_StepGate_Chapter);
		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done);
		TestEqual(TEXT("a Quest whose prerequisite is unmet: events heard before it was met"), F.Listener->Sequence.Num(), 0);

		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestEqual(TEXT("a Quest whose prerequisite is unmet: the events heard once it was met, in order"), F.Listener->SequenceText(),
			FString(TEXT("Chapter Activated, Chapter Ended")));
	}
	return true;
}

/**
 * With Force Forward Activation, Resolve Quest activates a Step that nothing has activated yet, completes it, and starts what the outcome
 * is wired to, all before the call returns. A Giver and prerequisites are both skipped. Only a Block still refuses, whether or not the call
 * is forced, and a refused call leaves nothing behind.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ForceCompletesAnUntouchedStep,
	"SimpleQuest.StepGate.ForceForwardActivationCompletesAStepNothingActivated", QuestStepGateTest::Flags)
bool FQuestStepGate_ForceCompletesAnUntouchedStep::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	AddExpectedMessagePlain(TEXT("it is Blocked"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);

	for (const bool bBehindEverything : { false, true })
	{
		const FString Case = bBehindEverything ? TEXT("with a Giver and an unmet prerequisite: ") : TEXT("nothing in the way: ");
		FFixture F;
		if (!F.Build(*this)) return false;
		if (bBehindEverything) { FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen); }
		FQuestStepGateTestAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Source);
		F.Register();
		F.ListenToTheOffer();
		if (bBehindEverything) { F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Gated)); }

		FQuestEventPayload Details;
		Details.CustomTag = TAG_StepGate_Other;
		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done, true, Details);
		TestEqual(*(Case + TEXT("the events Gated's subscribers heard, in order")), F.Listener->SequenceText(), FString(TEXT("Activated, Ended")));
		TestTrue(*(Case + TEXT("Gated completed")), F.IsCompleted(TAG_StepGate_Gated));
		TestFalse(*(Case + TEXT("Gated is Live after it completed")), F.IsLive(TAG_StepGate_Gated));
		TestNull(*(Case + TEXT("an objective for Gated, which never started")), F.LiveObjective(F.Gated));
		TestEqual(*(Case + TEXT("activations in Gated's history")), F.StartsOf(TAG_StepGate_Gated), 1);
		TestTrue(*(Case + TEXT("Gated's history has the custom tag that Resolve Quest passed")),
			F.QuestState->GetLatestEntry(TAG_StepGate_Gated).ActivationParamsSnapshot.CustomTag == TAG_StepGate_Other);
		TestTrue(*(Case + TEXT("Source went Live")), F.IsLive(TAG_StepGate_Source));
		TestTrue(*(Case + TEXT("Source was started with the custom tag that Resolve Quest passed")),
			F.Received(F.Source).IncomingParams.CustomTag == TAG_StepGate_Other);
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.Block(TAG_StepGate_Gated);
		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done, true);
		TestFalse(TEXT("Blocked: Gated completed"), F.IsCompleted(TAG_StepGate_Gated));

		F.ClearBlock(TAG_StepGate_Gated);
		F.StartLive(*this, F.Gated);
		TestFalse(TEXT("Blocked: Gated completed once it was activated after all"), F.IsCompleted(TAG_StepGate_Gated));
	}
	{
		// The activation that was waiting for the door is over, so opening the door starts nothing, not even while Chapter is being completed.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Chapter).AddFactLeaf(TAG_StepGate_DoorOpen);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner });
		F.Listener->Answers.Add(TEXT("Chapter Activated"), [&F]() { F.WorldState->AddFact(TAG_StepGate_DoorOpen); });
		F.RequestActivation(TAG_StepGate_Chapter);
		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done, true);
		TestEqual(TEXT("a Quest waiting for its prerequisite: the events heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Chapter Activated, Chapter Ended")));
	}
	return true;
}

/**
 * The same for a Quest, a Linked Questline under either of its tags, and a questline: stored until something activates it, or forced
 * through now. Nothing inside it starts, and what its outcome leads to happens.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestBeforeAQuestIsActive,
	"SimpleQuest.StepGate.ResolveQuestBeforeAQuestOrAQuestlineIsActive", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestBeforeAQuestIsActive::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const bool bForced : { false, true })
	{
		const FString How = bForced ? TEXT("forced, ") : TEXT("stored, ");
		for (const TCHAR* Which : { TEXT("a Quest"), TEXT("a Linked Questline by its placement"), TEXT("a Linked Questline by its own tag") })
		{
			const FString Case = How + Which + TEXT(": ");
			const bool bLinked = FCString::Strcmp(Which, TEXT("a Quest")) != 0;
			const bool bByItsOwnTag = FCString::Strstr(Which, TEXT("own tag")) != nullptr;
			FChapterFixture F;
			if (!F.Build(*this)) return false;
			if (bLinked) { FQuestStepGateTestAccess::MakeLinkedQuestline(F.Chapter, TAG_StepGate_Linked); }
			FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
			FQuestStepGateTestAccess::WireOutcome(F.Chapter, TAG_StepGate_Done, TAG_StepGate_Source);

			// The stored one is given before anything is loaded, when nobody can tell yet what a linked questline's own tag stands for.
			if (bForced) { F.Register(); }
			F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner });
			FQuestEventPayload Details;
			Details.CustomTag = TAG_StepGate_Other;
			F.Resolve(bByItsOwnTag ? TAG_StepGate_Linked : TAG_StepGate_Chapter, TAG_StepGate_Done, bForced, Details);
			if (!bForced)
			{
				TestEqual(*(Case + TEXT("events heard before anything activated Chapter")), F.Listener->Sequence.Num(), 0);
				F.Register();
				F.RequestActivation(TAG_StepGate_Chapter);
			}
			TestEqual(*(Case + TEXT("the events heard, in order")), F.Listener->SequenceText(), FString(TEXT("Chapter Activated, Chapter Ended")));
			TestTrue(*(Case + TEXT("quest state has Chapter's outcome")), F.QuestState->HasResolvedWith(TAG_StepGate_Chapter, TAG_StepGate_Done));
			TestFalse(*(Case + TEXT("Inner went Live")), F.IsLive(TAG_StepGate_Inner));
			TestTrue(*(Case + TEXT("Source, which Chapter's outcome is wired to, went Live")), F.IsLive(TAG_StepGate_Source));
			TestEqual(*(Case + TEXT("activations in Chapter's history")), F.StartsOf(TAG_StepGate_Chapter), 1);
			TestEqual(*(Case + TEXT("ENTRY RECORDED events for Chapter")), F.AnnouncedStartsOf(TAG_StepGate_Chapter), 1);
			if (bLinked) { TestTrue(*(Case + TEXT("the linked questline completed")), F.IsCompleted(TAG_StepGate_Linked)); }
			if (bForced)
			{
				const FQuestEntryArrival Activation = F.QuestState->GetLatestEntry(TAG_StepGate_Chapter);
				TestTrue(*(Case + TEXT("Chapter's history has the custom tag that Resolve Quest passed")),
					Activation.ActivationParamsSnapshot.CustomTag == TAG_StepGate_Other);
				TestTrue(*(Case + TEXT("Chapter's history says it was activated from outside the graph")),
					Activation.Provenance == EQuestActivationProvenance::ExternalAPI);
			}

			F.RequestActivation(TAG_StepGate_Chapter);
			TestTrue(*(Case + TEXT("Inner went Live when Chapter was activated a second time")), F.IsLive(TAG_StepGate_Inner));
		}
		{
			const FString Case = How + TEXT("a questline: ");
			FFixture F;
			if (!F.Build(*this)) return false;
			UQuestStepGateTestReward* Reward = NewObject<UQuestStepGateTestReward>(F.Graph.Get());
			FQuestStepGateTestAccess::AddQuestlineReward(F.Graph.Get(), TAG_StepGate_Done, Reward);
			FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
			if (bForced) { F.Register(); }
			F.FollowByName({ TAG_StepGate_Questline });
			F.Resolve(TAG_StepGate_Questline, TAG_StepGate_Done, bForced);
			if (!bForced)
			{
				TestEqual(*(Case + TEXT("events heard before it was started")), F.Listener->Sequence.Num(), 0);
				FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
			}
			TestEqual(*(Case + TEXT("the events heard, in order")), F.Listener->SequenceText(),
				FString(TEXT("StepGateFixture Activated, StepGateFixture Ended")));
			TestTrue(*(Case + TEXT("it completed")), F.IsCompleted(TAG_StepGate_Questline));
			TestFalse(*(Case + TEXT("Gated, which it starts with, went Live")), F.IsLive(TAG_StepGate_Gated));
			TestEqual(*(Case + TEXT("times its reward for the outcome was granted")), Reward->TimesGranted(), 1);
			TestEqual(*(Case + TEXT("starts in its history")), F.StartsOf(TAG_StepGate_Questline), 1);
		}
	}
	{
		// Placed twice, the questline's own tag doesn't say which placement is meant, so the outcome goes to neither.
		AddExpectedMessagePlain(TEXT("Use the tag of the placement"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::MakeLinkedQuestline(F.Chapter, TAG_StepGate_Linked);
		FQuestStepGateTestAccess::MakeLinkedQuestline(F.Nested, TAG_StepGate_Linked);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Resolve(TAG_StepGate_Linked, TAG_StepGate_Done);
		F.Register();
		F.StartLive(*this, F.Chapter);
		TestFalse(TEXT("stored, a questline placed twice: Chapter completed"), F.IsCompleted(TAG_StepGate_Chapter));
	}
	{
		// There is no graph to run, so all that can happen now is that the outcome is recorded and announced.
		FFixture F;
		if (!F.Build(*this)) return false;
		F.FollowByName({ TAG_StepGate_Questline });
		F.Resolve(TAG_StepGate_Questline, TAG_StepGate_Done, true);
		TestEqual(TEXT("forced, a questline that isn't loaded: the events heard"), F.Listener->SequenceText(),
			FString(TEXT("StepGateFixture Ended")));
		TestTrue(TEXT("forced, a questline that isn't loaded: quest state has its outcome"),
			F.QuestState->HasResolvedWith(TAG_StepGate_Questline, TAG_StepGate_Done));
	}
	return true;
}

/**
 * A quest that has finished, by completing or by being deactivated, ignores Resolve Quest unless it is forced. Forced, it completes again
 * with everything the outcome leads to, and isn't activated a second time. With Resettable Replay on, a Step that was reset because the
 * Quest it is in started over hasn't finished.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestOnAFinishedQuest,
	"SimpleQuest.StepGate.ResolveQuestCompletesAFinishedQuestAgainOnlyIfForced", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestOnAFinishedQuest::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	AddExpectedMessagePlain(TEXT("it has already finished"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 6);

	for (const bool bDeactivated : { false, true })
	{
		const FString Case = bDeactivated ? TEXT("deactivated: ") : TEXT("completed: ");
		FFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestUtility* Reward = nullptr;
		FQuestStepGateTestAccess::WireOutcome(F.Gated, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Questline, Reward));
		F.Register();
		if (!F.StartLive(*this, F.Gated)) return false;
		if (bDeactivated) { F.Deactivate(TAG_StepGate_Gated); } else if (!F.CompleteObjective(*this, F.Gated)) return false;
		F.ListenToTheOffer();
		F.Listener->Sequence.Reset();
		const int32 GrantedBefore = Reward->TimesActivated;

		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		TestEqual(*(Case + TEXT("events Gated's subscribers heard when the call wasn't forced")), F.Listener->Sequence.Num(), 0);

		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done, true);
		TestEqual(*(Case + TEXT("the events Gated's subscribers heard when it was")), F.Listener->SequenceText(), FString(TEXT("Ended")));
		TestEqual(*(Case + TEXT("times the reward was granted by the forced call")), Reward->TimesActivated - GrantedBefore, 1);
		TestTrue(*(Case + TEXT("Gated is Completed")), F.IsCompleted(TAG_StepGate_Gated));
		TestFalse(*(Case + TEXT("Gated is still Deactivated")), FQuestLifecycleQuery::IsDeactivated(F.WorldState, TAG_StepGate_Gated));
		TestEqual(*(Case + TEXT("activations in Gated's history")), F.StartsOf(TAG_StepGate_Gated), 1);
	}
	{
		// Resettable Replay goes by the fact a completion leaves for its path. Without an outcome there is none, and the Step has finished anyway.
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::SetResettable(F.Gated, true);
		F.Register();
		if (!F.StartLive(*this, F.Gated)) return false;
		F.Resolve(TAG_StepGate_Gated, FGameplayTag());
		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		F.RequestActivation(TAG_StepGate_Gated);
		TestTrue(TEXT("completed without an outcome, Resettable Replay on: Gated went Live when it was activated again"),
			F.IsLive(TAG_StepGate_Gated));
	}
	for (const bool bResettable : { false, true })
	{
		// With an outcome there is one, and FChapterFixture doesn't register those.
		FGameplayTag PathFacts[2];
		const FScopedFixtureGameplayTags PathTags(UE_PLUGIN_NAME, UE_MODULE_NAME, {
			{ PathFacts[0], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Path.StepGateFixture.Done") },
			{ PathFacts[1], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Inner.Path.StepGateFixture.Done") } });

		// Chapter starts Nested, and completes when Deep does. Inner is only ever activated from outside.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::WireExit(F.Deep, TAG_StepGate_Done, TAG_StepGate_Chapter);
		FQuestStepGateTestAccess::SetResettable(F.Chapter, bResettable);
		FQuestStepGateTestAccess::SetResettable(F.Inner, bResettable);
		F.Register();
		if (!F.StartLive(*this, F.Chapter) || !F.StartGiven(*this, F.Inner)) return false;
		if (!F.CompleteObjective(*this, F.Inner) || !F.CompleteObjective(*this, F.Deep)) return false;
		F.Resolve(TAG_StepGate_Inner, TAG_StepGate_Done);   // refused either way, because nothing has started over yet
		if (!F.StartLive(*this, F.Chapter)) return false;

		F.Resolve(TAG_StepGate_Inner, TAG_StepGate_Done);
		F.FollowByName({ TAG_StepGate_Inner });
		F.RequestActivation(TAG_StepGate_Inner);
		TestEqual(*FString::Printf(TEXT("Chapter started over, Resettable Replay %s: the events heard once Inner was activated, in order"),
			bResettable ? TEXT("on") : TEXT("off")), F.Listener->SequenceText(),
			FString(bResettable ? TEXT("Inner Activated, Inner Ended") : TEXT("Inner Activated")));
	}
	return true;
}

/**
 * A stored outcome belongs to the run it was stored for. Ending the questline's run, a new game, and a load each drop it, and so does a
 * subscriber to ACTIVATED that ends the quest just before it would be used. Resolving the quest from there replaces it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_StoredOutcomeIsDropped,
	"SimpleQuest.StepGate.AStoredOutcomeGoesWithTheRunItWasFor", QuestStepGateTest::Flags)
bool FQuestStepGate_StoredOutcomeIsDropped::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const TCHAR* Ending : { TEXT("End Questline Run"), TEXT("a new game"), TEXT("a load") })
	{
		// A new game and a load drop it for a questline that isn't loaded yet, too. End Questline Run is for one that is.
		const FString Case = FString(Ending) + TEXT(": ");
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		if (Case.StartsWith(TEXT("End"))) { F.Register(); }
		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		F.Resolve(TAG_StepGate_Questline, TAG_StepGate_Done);
		if (Case.StartsWith(TEXT("End")))             { FQuestStepGateTestAccess::EndQuestlineRun(F.Manager, F.Graph.Get()); }
		else if (Case.StartsWith(TEXT("a new game"))) { FQuestStepGateTestAccess::StartANewGame(F.Manager); }
		else { USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), FSimpleQuestSaveSnapshot(), false); }

		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		TestFalse(*(Case + TEXT("the questline completed with the outcome from before")), F.IsCompleted(TAG_StepGate_Questline));
		TestFalse(*(Case + TEXT("Gated completed with the outcome from before")), F.IsCompleted(TAG_StepGate_Gated));
		TestTrue(*(Case + TEXT("Gated, which the questline starts with, went Live")), F.IsLive(TAG_StepGate_Gated));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.FollowByName({ TAG_StepGate_Gated });
		F.Listener->Answers.Add(TEXT("Gated Activated"), [&F]() { F.Deactivate(TAG_StepGate_Gated); });
		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		F.RequestActivation(TAG_StepGate_Gated);
		TestEqual(TEXT("Deactivate Quest in ACTIVATED: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Gated Activated, Gated Deactivated")));
		F.StartLive(*this, F.Gated);
		TestFalse(TEXT("Deactivate Quest in ACTIVATED: Gated completed with the outcome from before"), F.IsCompleted(TAG_StepGate_Gated));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.FollowByName({ TAG_StepGate_Gated });
		F.Listener->Answers.Add(TEXT("Gated Activated"), [&F]() { F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Other); });
		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
		F.RequestActivation(TAG_StepGate_Gated);
		TestTrue(TEXT("Resolve Quest in ACTIVATED: Gated completed with that outcome"),
			F.QuestState->HasResolvedWith(TAG_StepGate_Gated, TAG_StepGate_Other));
		F.StartLive(*this, F.Gated);
		TestFalse(TEXT("Resolve Quest in ACTIVATED: Gated completed with the outcome from before too"),
			F.QuestState->HasResolvedWith(TAG_StepGate_Gated, TAG_StepGate_Done));
	}
	{
		// What a save says is running is over in a new game, even if it was never loaded.
		FFixture F;
		if (!F.Build(*this)) return false;
		FSimpleQuestSaveSnapshot Save;
		Save.UnfinishedRuns.Add(TAG_StepGate_Questline);
		USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
		FQuestStepGateTestAccess::StartANewGame(F.Manager);
		F.Register();
		F.Resolve(TAG_StepGate_Questline, TAG_StepGate_Done);
		TestFalse(TEXT("a new game after a load: the questline completed before it was started"), F.IsCompleted(TAG_StepGate_Questline));
	}
	return true;
}

/**
 * A save keeps an outcome that is waiting: one that Resolve Quest stored for a Step nothing has activated, and one that waits with an active
 * Step for its prerequisites, whether Resolve Quest or the Step's own objective decided it. It also keeps which Quests are running, so
 * Resolve Quest completes one of those after a load too.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestAcrossASave,
	"SimpleQuest.StepGate.ASaveKeepsWhatResolveQuestLeftWaiting", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestAcrossASave::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	// Saves in one game and loads in another, which is how a player comes back to it.
	for (const TCHAR* When : { TEXT("not activated"), TEXT("offered"), TEXT("running"), TEXT("finished by its objective") })
	{
		const FString Case = FString(When) + TEXT(" when saved: ");
		const bool bActivated = !Case.StartsWith(TEXT("not"));
		const bool bByObjective = Case.StartsWith(TEXT("finished"));
		FSimpleQuestSaveSnapshot Save;
		const auto SetUp = [this](FFixture& F)
		{
			if (!F.Build(*this)) return false;
			FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
			FQuestStepGateTestAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Source);
			return true;
		};
		{
			FFixture F;
			if (!SetUp(F)) return false;
			F.Register();
			if (Case.StartsWith(TEXT("offered"))) { F.Offer(TAG_StepGate_Gated); }
			else if (bActivated && !F.StartLive(*this, F.Gated)) return false;
			FQuestEventPayload Details;
			Details.CustomTag = TAG_StepGate_Other;
			if (!bByObjective) { F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done, false, Details); }
			else if (!F.CompleteObjective(*this, F.Gated)) return false;
			Save = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld());
		}

		FFixture F;
		if (!SetUp(F)) return false;
		USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
		F.Restore();
		if (!bActivated) { F.RequestActivation(TAG_StepGate_Gated); }
		TestFalse(*(Case + TEXT("Gated completed before the door was open")), F.IsCompleted(TAG_StepGate_Gated));
		TestNull(*(Case + TEXT("an objective for Gated, whose outcome is already decided")), F.LiveObjective(F.Gated));

		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestTrue(*(Case + TEXT("Gated completed with the outcome from the save once the door was open")),
			F.QuestState->HasResolvedWith(TAG_StepGate_Gated, TAG_StepGate_Done));
		TestTrue(*(Case + TEXT("Source went Live")), F.IsLive(TAG_StepGate_Source));
		TestEqual(*(Case + TEXT("Source was started with the custom tag that Resolve Quest passed before the save")),
			F.Received(F.Source).IncomingParams.CustomTag == TAG_StepGate_Other, !bByObjective);
	}
	for (const bool bRestoredFirst : { true, false })
	{
		// Chapter runs, but nothing in it is active: Nested still waits for the door.
		const FString Case = FString::Printf(TEXT("a Quest whose content waits, resolved %s it was restored: "),
			bRestoredFirst ? TEXT("after") : TEXT("before"));
		FSimpleQuestSaveSnapshot Save;
		const auto SetUp = [this](FChapterFixture& F)
		{
			if (!F.Build(*this)) return false;
			FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
			FQuestStepGateTestAccess::Prerequisites(F.Nested).AddFactLeaf(TAG_StepGate_DoorOpen);
			return true;
		};
		{
			FChapterFixture F;
			if (!SetUp(F)) return false;
			F.Register();
			F.RequestActivation(TAG_StepGate_Chapter);
			if (!TestTrue(*(Case + TEXT("Chapter had started when saved")), F.IsStarted(TAG_StepGate_Chapter))) return false;
			Save = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld());
		}

		FChapterFixture F;
		if (!SetUp(F)) return false;
		USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
		if (bRestoredFirst) { F.Restore(); }
		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done);
		if (!bRestoredFirst) { F.Restore(); }
		TestTrue(*(Case + TEXT("Chapter completed")), F.IsCompleted(TAG_StepGate_Chapter));
	}
	for (const bool bStep : { true, false })
	{
		// Between a load and Restore Quest Graphs, a quest that was running is not there yet to complete.
		const FString Case = bStep ? TEXT("a Step resolved right after the load: ") : TEXT("a questline resolved right after the load: ");
		FSimpleQuestSaveSnapshot Save;
		{
			FFixture F;
			if (!F.Build(*this)) return false;
			FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
			FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
			if (!TestTrue(*(Case + TEXT("Gated was Live when saved")), F.IsLive(TAG_StepGate_Gated))) return false;
			Save = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld());
		}

		FFixture F;
		if (!F.Build(*this)) return false;
		const FGameplayTag Resolved = bStep ? TAG_StepGate_Gated : TAG_StepGate_Questline;
		USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
		F.Resolve(Resolved, TAG_StepGate_Done);
		TestFalse(*(Case + TEXT("it completed before it was restored")), F.IsCompleted(Resolved));

		F.Restore();
		TestTrue(*(Case + TEXT("it completed once it was restored")), F.IsCompleted(Resolved));
		TestFalse(*(Case + TEXT("Gated is Live after that")), F.IsLive(TAG_StepGate_Gated));
	}
	return true;
}

/** Three things Resolve Quest also has to get right: which run a questline's tag means, a gate that is still waiting, and no outcome. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ResolveQuestInLessCommonCases,
	"SimpleQuest.StepGate.ResolveQuestInLessCommonCases", QuestStepGateTest::Flags)
bool FQuestStepGate_ResolveQuestInLessCommonCases::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		// The questline that Chapter places is also running on its own, and its tag means that run.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::MakeLinkedQuestline(F.Chapter, TAG_StepGate_Linked);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		const TStrongObjectPtr<UQuestlineGraph> OnItsOwn(NewObject<UQuestlineGraph>(GetTransientPackage()));
		FQuestStepGateTestAccess::SetIdentity(OnItsOwn.Get(), TAG_StepGate_Linked);
		FQuestStepGateTestAccess::StartQuestline(F.Manager, OnItsOwn.Get());
		if (!F.StartLive(*this, F.Chapter)) return false;

		F.Resolve(TAG_StepGate_Linked, TAG_StepGate_Done);
		TestTrue(TEXT("placed and running on its own: the questline completed"), F.IsCompleted(TAG_StepGate_Linked));
		TestFalse(TEXT("placed and running on its own: Chapter, its placement, completed"), F.IsCompleted(TAG_StepGate_Chapter));
		TestTrue(TEXT("placed and running on its own: Inner, inside the placement, is still Live"), F.IsLive(TAG_StepGate_Inner));
	}
	{
		// A gate inside Chapter stops waiting when Chapter is resolved, even though it leads out of Chapter.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestGate* Gate = nullptr;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, F.AddUtility(TAG_StepGate_Chapter, Gate));
		FQuestStepGateTestAccess::Prerequisites(Gate).AddFactLeaf(TAG_StepGate_DoorOpen);
		FQuestStepGateTestAccess::WireForward(Gate, TAG_StepGate_Source);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;

		F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done);
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestFalse(TEXT("a waiting gate: Source, which it leads to, went Live after Chapter was resolved"), F.IsLive(TAG_StepGate_Source));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestReward* Reward = NewObject<UQuestStepGateTestReward>(F.Graph.Get());
		FQuestStepGateTestAccess::AddQuestlineReward(F.Graph.Get(), TAG_StepGate_Done, Reward);
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());

		F.Resolve(TAG_StepGate_Questline, FGameplayTag());
		TestTrue(TEXT("a questline resolved without an outcome: it completed"), F.IsCompleted(TAG_StepGate_Questline));
		TestFalse(TEXT("a questline resolved without an outcome: Gated is still Live"), F.IsLive(TAG_StepGate_Gated));
		TestEqual(TEXT("a questline resolved without an outcome: times its reward for Done was granted"), Reward->TimesGranted(), 0);
	}
	return true;
}

/**
 * Blocking a Quest blocks every Step and Quest inside it, at any depth, and unblocking it clears them all, even a Step that was Blocked on
 * its own. Each of the two calls can be told to leave the inside alone. The Blueprint functions and the two utility nodes pass that along.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockReachesInsideAQuest,
	"SimpleQuest.StepGate.BlockReachesInsideAQuest", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockReachesInsideAQuest::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	/** Which of these are Blocked, so that one check says all of it. */
	const auto Blocked = [](const FChapterFixture& F)
	{
		TArray<FString> Names;
		if (F.IsBlocked(TAG_StepGate_Chapter)) { Names.Add(TEXT("Chapter")); }
		if (F.IsBlocked(TAG_StepGate_Inner))   { Names.Add(TEXT("Inner")); }
		if (F.IsBlocked(TAG_StepGate_Nested))  { Names.Add(TEXT("Nested")); }
		if (F.IsBlocked(TAG_StepGate_Deep))    { Names.Add(TEXT("Deep")); }
		if (F.IsBlocked(TAG_StepGate_Source))  { Names.Add(TEXT("Source")); }
		return FString::Join(Names, TEXT(", "));
	};
	const FString Everything = TEXT("Chapter, Inner, Nested, Deep");

	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.ListenToBlocks({ TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested, TAG_StepGate_Deep });

		F.Block(TAG_StepGate_Chapter);
		TestEqual(TEXT("Blocked after blocking Chapter"), Blocked(F), Everything);
		for (const TCHAR* Each : { TEXT("Chapter Blocked"), TEXT("Inner Blocked"), TEXT("Nested Blocked"), TEXT("Deep Blocked") })
		{
			TestEqual(*FString::Printf(TEXT("times subscribers heard '%s'"), Each), F.Listener->Count(Each), 1);
		}
		F.ClearBlock(TAG_StepGate_Chapter);
		TestEqual(TEXT("Blocked after unblocking Chapter"), Blocked(F), FString());
		for (const TCHAR* Each : { TEXT("Chapter Unblocked"), TEXT("Inner Unblocked"), TEXT("Nested Unblocked"), TEXT("Deep Unblocked") })
		{
			TestEqual(*FString::Printf(TEXT("times subscribers heard '%s'"), Each), F.Listener->Count(Each), 1);
		}
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.Block(TAG_StepGate_Chapter, false);
		TestEqual(TEXT("Blocked after blocking only Chapter"), Blocked(F), FString(TEXT("Chapter")));

		// Chapter is Blocked already, and blocking it again still reaches inside.
		F.Block(TAG_StepGate_Chapter);
		TestEqual(TEXT("Blocked after blocking Chapter again, inside included"), Blocked(F), Everything);
		F.ClearBlock(TAG_StepGate_Chapter, false);
		TestEqual(TEXT("Blocked after unblocking only Chapter"), Blocked(F), FString(TEXT("Inner, Nested, Deep")));

		// And the same the other way: Chapter isn't Blocked any more, and unblocking it still reaches inside.
		F.ClearBlock(TAG_StepGate_Chapter);
		TestEqual(TEXT("Blocked after unblocking Chapter again, inside included"), Blocked(F), FString());
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.Block(TAG_StepGate_Deep);
		F.ListenToBlocks({ TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested, TAG_StepGate_Deep });
		F.Block(TAG_StepGate_Chapter);
		TestEqual(TEXT("times subscribers heard BLOCKED for Deep, which was Blocked already"), F.Listener->Count(TEXT("Deep Blocked")), 0);
		F.ClearBlock(TAG_StepGate_Chapter);
		TestEqual(TEXT("Blocked after blocking Deep on its own, then blocking and unblocking Chapter"), Blocked(F), FString());
	}
	{
		// What a designer uses: the Blueprint functions, then the two nodes in a graph.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestSetBlocked* SetBlocked = nullptr;
		UQuestStepGateTestClearBlocked* ClearBlocked = nullptr;
		FQuestStepGateTestAccess::WireOutcome(F.Source, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Questline, SetBlocked));
		FQuestStepGateTestAccess::WireOutcome(F.Gated, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Questline, ClearBlocked));
		F.Register();

		const UWorld* World = F.World.GetTestWorld();
		USimpleQuestBlueprintLibrary::SetQuestBlocked(World, TAG_StepGate_Chapter, FQuestEventPayload(), false, false);
		TestEqual(TEXT("Blocked after Set Quest Blocked without Block Inner Graphs"), Blocked(F), FString(TEXT("Chapter")));
		USimpleQuestBlueprintLibrary::SetQuestBlocked(World, TAG_StepGate_Chapter);
		TestEqual(TEXT("Blocked after Set Quest Blocked as it comes"), Blocked(F), Everything);
		USimpleQuestBlueprintLibrary::ClearQuestBlocked(World, TAG_StepGate_Chapter, FQuestEventPayload(), false);
		TestEqual(TEXT("Blocked after Clear Quest Blocked without Unblock Inner Graphs"), Blocked(F), FString(TEXT("Inner, Nested, Deep")));
		USimpleQuestBlueprintLibrary::ClearQuestBlocked(World, TAG_StepGate_Chapter);
		TestEqual(TEXT("Blocked after Clear Quest Blocked as it comes"), Blocked(F), FString());

		for (const bool bInnerGraphs : { true, false })
		{
			const TCHAR* Which = bInnerGraphs ? TEXT("as it comes") : TEXT("with the checkbox off");
			if (!bInnerGraphs)
			{
				FQuestStepGateTestAccess::SetInnerGraphs(SetBlocked, false);
				FQuestStepGateTestAccess::SetInnerGraphs(ClearBlocked, false);
			}
			FQuestStepGateTestAccess::AddTarget(SetBlocked, TAG_StepGate_Chapter);
			FQuestStepGateTestAccess::AddTarget(ClearBlocked, TAG_StepGate_Chapter);

			F.Resolve(TAG_StepGate_Source, TAG_StepGate_Done, true);
			TestEqual(*FString::Printf(TEXT("Blocked after a Set Blocked node, %s"), Which), Blocked(F),
				bInnerGraphs ? Everything : FString(TEXT("Chapter")));
			if (!bInnerGraphs) { F.Block(TAG_StepGate_Chapter); }
			F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done, true);
			TestEqual(*FString::Printf(TEXT("Blocked after a Clear Blocked node, %s"), Which), Blocked(F),
				bInnerGraphs ? FString() : FString(TEXT("Inner, Nested, Deep")));
		}
	}
	return true;
}

/**
 * Blocking or unblocking a Quest is one change, not one per Step. A subscriber to the first BLOCKED already finds everything Blocked, and a
 * subscriber to the first UNBLOCKED finds everything clear. Anything the block was holding back goes on only after the last UNBLOCKED, so
 * what comes next inside the Quest starts instead of refusing. Undoing the call from inside one of its events holds.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockingAQuestIsOneChange,
	"SimpleQuest.StepGate.BlockingAQuestIsOneChange", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockingAQuestIsOneChange::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		// Inner has finished and waits for the door. Then Chapter is Blocked, and the door opens.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::Prerequisites(F.Inner).AddFactLeaf(TAG_StepGate_DoorOpen);
		FQuestStepGateTestAccess::WireOutcome(F.Inner, TAG_StepGate_Done, TAG_StepGate_Nested);
		F.Register();
		if (!F.StartLive(*this, F.Chapter) || !F.CompleteObjective(*this, F.Inner)) return false;
		F.ListenToBlocks({ TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested, TAG_StepGate_Deep });
		F.FollowByName({ TAG_StepGate_Inner, TAG_StepGate_Nested, TAG_StepGate_Deep });

		bool bDeepWasBlocked = false;
		F.Listener->Answers.Add(TEXT("Chapter Blocked"), [&]() { bDeepWasBlocked = F.IsBlocked(TAG_StepGate_Deep); });
		F.Block(TAG_StepGate_Chapter);
		TestTrue(TEXT("Deep is Blocked by the time Chapter's BLOCKED arrives"), bDeepWasBlocked);
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestFalse(TEXT("Inner completed while Chapter was Blocked"), F.IsCompleted(TAG_StepGate_Inner));

		bool bDeepWasClear = false;
		F.Listener->Answers.Add(TEXT("Chapter Unblocked"), [&]() { bDeepWasClear = !F.IsBlocked(TAG_StepGate_Deep); });
		F.Listener->Sequence.Reset();
		F.ClearBlock(TAG_StepGate_Chapter);
		TestTrue(TEXT("Deep is clear by the time Chapter's UNBLOCKED arrives"), bDeepWasClear);
		TestTrue(TEXT("Inner completed once Chapter was unblocked"), F.IsCompleted(TAG_StepGate_Inner));
		TestTrue(TEXT("Deep, which comes next, went Live"), F.IsLive(TAG_StepGate_Deep));
		const int32 LastUnblocked = F.Listener->Sequence.FindLastByPredicate([](const FString& Each) { return Each.EndsWith(TEXT("Unblocked")); });
		TestTrue(TEXT("Inner completed after the last UNBLOCKED"), LastUnblocked != INDEX_NONE
			&& F.Listener->Sequence.IndexOfByKey(TEXT("Inner Ended")) > LastUnblocked);
	}
	{
		// Undone from inside: no BLOCKED for what isn't Blocked any more, and no UNBLOCKED for what is Blocked again.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.ListenToBlocks({ TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested, TAG_StepGate_Deep });
		F.Listener->Answers.Add(TEXT("Chapter Blocked"), [&]() { F.ClearBlock(TAG_StepGate_Chapter); });
		F.Block(TAG_StepGate_Chapter);
		TestFalse(TEXT("unblocked from Chapter's BLOCKED: Deep is Blocked"), F.IsBlocked(TAG_StepGate_Deep));
		TestEqual(TEXT("unblocked from Chapter's BLOCKED: times subscribers heard BLOCKED for Deep"), F.Listener->Count(TEXT("Deep Blocked")), 0);

		F.Block(TAG_StepGate_Chapter);
		F.Listener->Sequence.Reset();
		F.Listener->Answers.Add(TEXT("Chapter Unblocked"), [&]() { F.Block(TAG_StepGate_Chapter); });
		F.ClearBlock(TAG_StepGate_Chapter);
		TestTrue(TEXT("blocked from Chapter's UNBLOCKED: Deep is Blocked"), F.IsBlocked(TAG_StepGate_Deep));
		TestEqual(TEXT("blocked from Chapter's UNBLOCKED: times subscribers heard UNBLOCKED for Deep"), F.Listener->Count(TEXT("Deep Unblocked")), 0);
	}
	{
		// An offer inside Chapter closes and opens with it.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.Offer(TAG_StepGate_Inner);
		F.ListenToBlocks({ TAG_StepGate_Inner });
		if (!TestTrue(TEXT("an offer: Inner is Enabled before the block"), F.IsEnabled(TAG_StepGate_Inner))) return false;

		F.Block(TAG_StepGate_Chapter);
		AddExpectedMessagePlain(TEXT("refused - "), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		F.Give(TAG_StepGate_Inner);
		TestFalse(TEXT("an offer: Inner went Live when given while Chapter was Blocked"), F.IsLive(TAG_StepGate_Inner));
		F.ClearBlock(TAG_StepGate_Chapter);
		TestEqual(TEXT("an offer: what Inner's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Inner Blocked, Inner Disabled, Inner Unblocked, Inner Enabled")));
		F.Give(TAG_StepGate_Inner);
		TestTrue(TEXT("an offer: Inner went Live when given after the block was cleared"), F.IsLive(TAG_StepGate_Inner));
	}
	{
		// Also Deactivate ends Chapter as well as blocking it, and since the block reaches what is inside, so does the deactivation.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.ListenToBlocks({ TAG_StepGate_Chapter });
		F.ListenByName({ TAG_StepGate_Chapter });
		F.Block(TAG_StepGate_Chapter, true, true);
		TestTrue(TEXT("Also Deactivate: Inner is Blocked"), F.IsBlocked(TAG_StepGate_Inner));
		TestEqual(TEXT("Also Deactivate: what Chapter's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Chapter Blocked, Chapter Deactivated")));
		TestFalse(TEXT("Also Deactivate: Inner is Live"), F.IsLive(TAG_StepGate_Inner));
	}
	{
		// With Block Inner Graphs off, the block stops at Chapter, and so does the deactivation: Chapter's graph decides, and Inner keeps it running.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.ListenToBlocks({ TAG_StepGate_Chapter });
		F.ListenByName({ TAG_StepGate_Chapter });
		F.Block(TAG_StepGate_Chapter, false, true);
		TestEqual(TEXT("Also Deactivate with Block Inner Graphs off: what Chapter's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Chapter Blocked")));
		TestTrue(TEXT("Also Deactivate with Block Inner Graphs off: Inner is still Live"), F.IsLive(TAG_StepGate_Inner));
	}
	return true;
}

/**
 * A linked questline's own tag stands for the node that places it, for Block, Clear, and Deactivate too, while it is placed only once. Placed
 * twice, it doesn't say which, so nothing happens and the log says so. Blocked before anything that places it is loaded, the block moves
 * to the placement when that loads.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockByALinkedQuestlinesTag,
	"SimpleQuest.StepGate.BlockByALinkedQuestlinesTag", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockByALinkedQuestlinesTag::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::MakeLinkedQuestline(F.Chapter, TAG_StepGate_Linked);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		F.ListenByName({ TAG_StepGate_Chapter });

		F.Block(TAG_StepGate_Linked);
		TestTrue(TEXT("Chapter, the placement, is Blocked"), F.IsBlocked(TAG_StepGate_Chapter));
		TestTrue(TEXT("Inner, inside it, is Blocked"), F.IsBlocked(TAG_StepGate_Inner));
		TestTrue(TEXT("the linked questline's own tag reads Blocked"), F.IsBlocked(TAG_StepGate_Linked));
		F.ClearBlock(TAG_StepGate_Linked);
		TestFalse(TEXT("Chapter is Blocked after the clear"), F.IsBlocked(TAG_StepGate_Chapter));
		TestFalse(TEXT("Inner is Blocked after the clear"), F.IsBlocked(TAG_StepGate_Inner));
		TestFalse(TEXT("the linked questline's own tag reads Blocked after the clear"), F.IsBlocked(TAG_StepGate_Linked));

		if (!F.StartLive(*this, F.Chapter)) return false;
		F.Deactivate(TAG_StepGate_Linked);
		TestEqual(TEXT("DEACTIVATED events for Chapter while Inner keeps it running"), F.Listener->Count(TEXT("Chapter Deactivated")), 0);
		F.DeactivateWithInnerGraphs(TAG_StepGate_Linked);
		TestEqual(TEXT("DEACTIVATED events for Chapter"), F.Listener->Count(TEXT("Chapter Deactivated")), 1);
		TestFalse(TEXT("Inner is Live after Deactivate Inner Graphs by the questline's tag"), F.IsLive(TAG_StepGate_Inner));
	}
	{
		AddExpectedMessagePlain(TEXT("Use the tag of the placement"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 4);

		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::MakeLinkedQuestline(F.Chapter, TAG_StepGate_Linked);
		FQuestStepGateTestAccess::MakeLinkedQuestline(F.Nested, TAG_StepGate_Linked);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);

		// The first Warning comes from here: Blocked before it was loaded, and it turns out to be placed twice.
		F.Block(TAG_StepGate_Linked);
		F.Register();
		TestFalse(TEXT("placed twice, Blocked before it was loaded: Chapter is Blocked"), F.IsBlocked(TAG_StepGate_Chapter));
		TestFalse(TEXT("placed twice, Blocked before it was loaded: its own tag still reads Blocked"), F.IsBlocked(TAG_StepGate_Linked));

		if (!F.StartLive(*this, F.Chapter)) return false;
		F.Block(TAG_StepGate_Linked);
		TestFalse(TEXT("placed twice: Chapter is Blocked"), F.IsBlocked(TAG_StepGate_Chapter));
		TestFalse(TEXT("placed twice: Nested is Blocked"), F.IsBlocked(TAG_StepGate_Nested));
		F.Block(TAG_StepGate_Chapter);
		F.ClearBlock(TAG_StepGate_Linked);
		TestTrue(TEXT("placed twice: Chapter is still Blocked after a clear on the questline's tag"), F.IsBlocked(TAG_StepGate_Chapter));
		F.Deactivate(TAG_StepGate_Linked);
		TestTrue(TEXT("placed twice: Inner is still Live"), F.IsLive(TAG_StepGate_Inner));
	}
	{
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::MakeLinkedQuestline(F.Chapter, TAG_StepGate_Linked);
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Block(TAG_StepGate_Linked);
		F.Register();
		TestTrue(TEXT("Blocked before it was loaded: Chapter is Blocked once it is"), F.IsBlocked(TAG_StepGate_Chapter));
		F.RequestActivation(TAG_StepGate_Chapter);
		TestFalse(TEXT("Blocked before it was loaded: Chapter started"), F.IsStarted(TAG_StepGate_Chapter));

		// Loading it again, as every level that uses it does, leaves the block as it was, so one clear is still enough.
		F.Register();
		F.ClearBlock(TAG_StepGate_Linked);
		TestFalse(TEXT("Blocked before it was loaded: Chapter is Blocked after one clear"), F.IsBlocked(TAG_StepGate_Chapter));
		TestFalse(TEXT("Blocked before it was loaded: its own tag reads Blocked after one clear"), F.IsBlocked(TAG_StepGate_Linked));
		F.StartLive(*this, F.Chapter);
	}
	return true;
}

/**
 * Blocking a questline that runs on its own blocks everything in it. A Blocked one refuses to start, loaded or not, and says why. Clearing the
 * block doesn't start it: that takes another Start Questline, which completes it at once if Resolve Quest had stored an outcome.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ABlockedQuestlineDoesNotStart,
	"SimpleQuest.StepGate.ABlockedQuestlineDoesNotStart", QuestStepGateTest::Flags)
bool FQuestStepGate_ABlockedQuestlineDoesNotStart::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const bool bLoaded : { true, false })
	{
		const TCHAR* Which = bLoaded ? TEXT("loaded") : TEXT("not loaded yet");
		const auto Label = [Which](const TCHAR* Claim) { return FString::Printf(TEXT("%s: %s"), Which, Claim); };

		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		F.Signals->SubscribeMessage<FQuestActivationFailedEvent>(TAG_StepGate_Questline, F.Listener.Get(),
			&UQuestStepGateTestListener::OnActivationFailed, FSignalRoutingDefaults::ExactOnly);
		if (bLoaded) { F.Register(); }

		F.Block(TAG_StepGate_Questline);
		TestTrue(*Label(TEXT("the questline is Blocked")), F.IsBlocked(TAG_StepGate_Questline));
		TestEqual(*Label(TEXT("Gated, inside it, is Blocked")), F.IsBlocked(TAG_StepGate_Gated), bLoaded);
		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		TestFalse(*Label(TEXT("the questline started while Blocked")), F.IsStarted(TAG_StepGate_Questline));
		TestFalse(*Label(TEXT("Gated started while its questline was Blocked")), F.IsStarted(TAG_StepGate_Gated));
		TestEqual(*Label(TEXT("ACTIVATION FAILED events that name the block")),
			F.Listener->ActivationFailuresFor(EQuestActivationBlocker::Blocked), 1);

		F.ClearBlock(TAG_StepGate_Questline);
		TestFalse(*Label(TEXT("the questline started when the block was cleared")), F.IsStarted(TAG_StepGate_Questline));
		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		TestTrue(*Label(TEXT("Gated went Live when the questline was started again")), F.IsLive(TAG_StepGate_Gated));

		F.Block(TAG_StepGate_Questline);
		TestTrue(*Label(TEXT("running: Gated is Blocked")), F.IsBlocked(TAG_StepGate_Gated));
		TestTrue(*Label(TEXT("running: Gated is still Live")), F.IsLive(TAG_StepGate_Gated));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		F.Resolve(TAG_StepGate_Questline, TAG_StepGate_Done);
		F.Block(TAG_StepGate_Questline);
		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		TestFalse(TEXT("with a stored outcome: the questline completed while Blocked"), F.IsCompleted(TAG_StepGate_Questline));
		F.ClearBlock(TAG_StepGate_Questline);
		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		TestTrue(TEXT("with a stored outcome: the questline completed with it once it started"),
			F.QuestState->HasResolvedWith(TAG_StepGate_Questline, TAG_StepGate_Done));
	}
	return true;
}

/**
 * A Blocked Quest doesn't complete. If something inside it reaches its exit anyway, because the block didn't reach inside or came at that very
 * moment, the Quest completes once the block is cleared, and what comes next starts then. The same goes for a linked questline and for one
 * that runs on its own. Ending the Quest in the meantime calls the completion off.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ABlockedQuestCompletesOnceCleared,
	"SimpleQuest.StepGate.ABlockedQuestCompletesOnceCleared", QuestStepGateTest::Flags)
bool FQuestStepGate_ABlockedQuestCompletesOnceCleared::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	/** Chapter holds Inner, whose outcome is wired to Chapter's exit, and Chapter leads to Source. */
	const auto SetUp = [this](FChapterFixture& F, const bool bLinked)
	{
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::WireExit(F.Inner, TAG_StepGate_Done, TAG_StepGate_Chapter);
		FQuestStepGateTestAccess::WireOutcome(F.Chapter, TAG_StepGate_Done, TAG_StepGate_Source);
		if (bLinked)
		{
			FQuestStepGateTestAccess::MakeLinkedQuestline(F.Chapter, TAG_StepGate_Linked);
			FQuestStepGateTestAccess::WireQuestlineExit(F.Inner, TAG_StepGate_Done, TAG_StepGate_Linked);
		}
		return true;
	};

	for (const bool bLinked : { false, true })
	{
		for (const bool bFromInside : { false, true })
		{
			const FString Case = FString::Printf(TEXT("%s, Blocked %s: "), bLinked ? TEXT("a Linked Questline") : TEXT("a Quest"),
				bFromInside ? TEXT("from Inner's COMPLETED") : TEXT("without its inner graph"));

			FChapterFixture F;
			if (!SetUp(F, bLinked)) return false;
			F.Register();
			F.ListenByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner });
			if (!F.StartLive(*this, F.Chapter)) return false;
			if (bFromInside) { F.Listener->Answers.Add(TEXT("Inner Ended"), [&]() { F.Block(TAG_StepGate_Chapter); }); }
			else { F.Block(TAG_StepGate_Chapter, false); }

			if (!F.CompleteObjective(*this, F.Inner)) return false;
			TestTrue(*(Case + TEXT("Inner completed")), F.IsCompleted(TAG_StepGate_Inner));
			TestFalse(*(Case + TEXT("Chapter completed while Blocked")), F.IsCompleted(TAG_StepGate_Chapter));
			TestFalse(*(Case + TEXT("the linked questline completed while Blocked")), F.IsCompleted(TAG_StepGate_Linked));
			TestFalse(*(Case + TEXT("Source went Live while Chapter was Blocked")), F.IsLive(TAG_StepGate_Source));

			F.ClearBlock(TAG_StepGate_Chapter);
			TestTrue(*(Case + TEXT("Chapter completed with its outcome once the block was cleared")),
				F.QuestState->HasResolvedWith(TAG_StepGate_Chapter, TAG_StepGate_Done));
			TestEqual(*(Case + TEXT("the linked questline completed with it")),
				F.QuestState->HasResolvedWith(TAG_StepGate_Linked, TAG_StepGate_Done), bLinked);
			TestTrue(*(Case + TEXT("Source went Live then")), F.IsLive(TAG_StepGate_Source));
			TestEqual(*(Case + TEXT("what subscribers heard, in order")), F.Listener->SequenceText(), FString(TEXT("Inner Ended, Chapter Ended")));
		}
	}
	for (const bool bEnded : { false, true })
	{
		const FString Case = bEnded ? TEXT("a questline on its own, whose run was ended: ") : TEXT("a questline on its own: ");
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		FQuestStepGateTestAccess::WireQuestlineExit(F.Gated, TAG_StepGate_Done, TAG_StepGate_Questline);
		FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get());
		F.Block(TAG_StepGate_Questline, false);
		if (!F.CompleteObjective(*this, F.Gated)) return false;
		TestTrue(*(Case + TEXT("Gated completed")), F.IsCompleted(TAG_StepGate_Gated));
		TestFalse(*(Case + TEXT("it completed while Blocked")), F.IsCompleted(TAG_StepGate_Questline));

		if (bEnded) { FQuestStepGateTestAccess::EndQuestlineRun(F.Manager, F.Graph.Get()); }
		TestEqual(*(Case + TEXT("its completion still waits")), F.IsHolding(TAG_StepGate_Questline), !bEnded);
		F.ClearBlock(TAG_StepGate_Questline);
		TestEqual(*(Case + TEXT("it completed once the block was cleared")), F.IsCompleted(TAG_StepGate_Questline), !bEnded);
	}
	{
		FChapterFixture F;
		if (!SetUp(F, false)) return false;
		F.Register();
		F.ListenByName({ TAG_StepGate_Chapter });
		if (!F.StartLive(*this, F.Chapter)) return false;
		F.Block(TAG_StepGate_Chapter, false);
		if (!F.CompleteObjective(*this, F.Inner)) return false;
		F.Deactivate(TAG_StepGate_Chapter);
		F.ClearBlock(TAG_StepGate_Chapter);
		TestEqual(TEXT("deactivated while it waited: what Chapter's subscribers heard"), F.Listener->SequenceText(),
			FString(TEXT("Chapter Deactivated")));
		TestFalse(TEXT("deactivated while it waited: Source went Live"), F.IsLive(TAG_StepGate_Source));
	}
	{
		// Saved while it waits, and cleared after the load.
		FSimpleQuestSaveSnapshot Save;
		{
			FChapterFixture F;
			if (!SetUp(F, false)) return false;
			F.Register();
			if (!F.StartLive(*this, F.Chapter)) return false;
			F.Block(TAG_StepGate_Chapter, false);
			if (!F.CompleteObjective(*this, F.Inner)) return false;
			Save = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld());
		}
		FChapterFixture F;
		if (!SetUp(F, false)) return false;
		USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
		F.Restore();
		TestFalse(TEXT("across a save: Chapter completed before the block was cleared"), F.IsCompleted(TAG_StepGate_Chapter));
		F.ClearBlock(TAG_StepGate_Chapter);
		TestTrue(TEXT("across a save: Chapter completed with its outcome once the block was cleared"),
			F.QuestState->HasResolvedWith(TAG_StepGate_Chapter, TAG_StepGate_Done));
		TestTrue(TEXT("across a save: Source went Live"), F.IsLive(TAG_StepGate_Source));
	}
	return true;
}

/**
 * A Quest that was already waiting for its prerequisites when it was Blocked waits out the block too. It starts once both are out of the way,
 * whichever goes first, and also if the game was saved and loaded in between.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_AWaitingQuestWaitsOutTheBlock,
	"SimpleQuest.StepGate.AWaitingQuestWaitsOutTheBlock", QuestStepGateTest::Flags)
bool FQuestStepGate_AWaitingQuestWaitsOutTheBlock::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	const auto SetUp = [this](FChapterFixture& F)
	{
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FQuestStepGateTestAccess::Prerequisites(F.Nested).AddFactLeaf(TAG_StepGate_DoorOpen);
		FQuestStepGateTestAccess::SetSaveId(F.Nested, FGuid(0, 0, 0, 1));
		return true;
	};
	for (const bool bDoorFirst : { true, false })
	{
		const FString Case = bDoorFirst ? TEXT("the door opens first: ") : TEXT("the block is cleared first: ");
		FChapterFixture F;
		if (!SetUp(F)) return false;
		F.Register();
		F.RequestActivation(TAG_StepGate_Nested);
		if (!TestTrue(*(Case + TEXT("Nested waits for the door")), F.IsWaiting(F.Nested))) return false;
		F.Block(TAG_StepGate_Nested);
		if (bDoorFirst) { F.WorldState->AddFact(TAG_StepGate_DoorOpen); } else { F.ClearBlock(TAG_StepGate_Nested); }
		TestFalse(*(Case + TEXT("Nested started with the other still in the way")), F.IsStarted(TAG_StepGate_Nested));
		if (bDoorFirst) { F.ClearBlock(TAG_StepGate_Nested); } else { F.WorldState->AddFact(TAG_StepGate_DoorOpen); }
		TestTrue(*(Case + TEXT("Deep, inside Nested, went Live once both were out of the way")), F.IsLive(TAG_StepGate_Deep));
	}

	FSimpleQuestSaveSnapshot Save;
	{
		FChapterFixture F;
		if (!SetUp(F)) return false;
		F.Register();
		F.RequestActivation(TAG_StepGate_Nested);
		F.Block(TAG_StepGate_Nested);
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		Save = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld());
	}
	FChapterFixture F;
	if (!SetUp(F)) return false;
	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
	F.Restore();
	TestFalse(TEXT("across a save: Nested started by loading while it was Blocked"), F.IsStarted(TAG_StepGate_Nested));
	F.ClearBlock(TAG_StepGate_Nested);
	TestTrue(TEXT("across a save: Deep, inside Nested, went Live once the block was cleared"), F.IsLive(TAG_StepGate_Deep));
	return true;
}

/*----------------------------------------------------------------------------------------------------------------------
 * Saving anywhere
 *--------------------------------------------------------------------------------------------------------------------*/

namespace QuestStepGateTest
{
	/** Path facts for everything FChapterFixture has, three facts of the game's own, and two kinds of reward. */
	FGameplayTag TAG_StepGate_SavePaths[6];
	FGameplayTag TAG_StepGate_FactA;
	FGameplayTag TAG_StepGate_FactB;
	FGameplayTag TAG_StepGate_FactC;
	FGameplayTag TAG_StepGate_Key;
	FGameplayTag TAG_StepGate_Group;
	FGameplayTag TAG_StepGate_Coin;
	FGameplayTag TAG_StepGate_Gem;

	struct FSaveTags : FScopedFixtureGameplayTags
	{
		FSaveTags() : FScopedFixtureGameplayTags(UE_PLUGIN_NAME, UE_MODULE_NAME, {
			{ TAG_StepGate_SavePaths[0], TEXT("SimpleQuest.State.StepGateFixture.Path.StepGateFixture.Done") },
			{ TAG_StepGate_SavePaths[1], TEXT("SimpleQuest.State.StepGateLinked.Path.StepGateFixture.Done") },
			{ TAG_StepGate_SavePaths[2], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Path.StepGateFixture.Done") },
			{ TAG_StepGate_SavePaths[3], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Inner.Path.StepGateFixture.Done") },
			{ TAG_StepGate_SavePaths[4], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Path.StepGateFixture.Done") },
			{ TAG_StepGate_SavePaths[5], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Nested.Deep.Path.StepGateFixture.Done") },
			{ TAG_StepGate_FactA, TEXT("StepGateFixture.FactA") },
			{ TAG_StepGate_FactB, TEXT("StepGateFixture.FactB") },
			{ TAG_StepGate_FactC, TEXT("StepGateFixture.FactC") },
			{ TAG_StepGate_Key,   TEXT("StepGateFixture.Key") },
			{ TAG_StepGate_Group, TEXT("StepGateFixture.Group") },
			{ TAG_StepGate_Coin,  TEXT("SimpleQuest.Reward.StepGateFixture.Coin") },
			{ TAG_StepGate_Gem,   TEXT("SimpleQuest.Reward.StepGateFixture.Gem") } })
		{
		}
	};

	/**
	 * FChapterFixture with something wired to everything a completion can lead to. Gated's completion deactivates Source, adds facts, grants
	 * rewards, opens an Activation Group, blocks and unblocks two quests, and starts Chapter, a Linked Questline. Inside it, a counter of two
	 * (Inner) leads to a Quest (Nested) whose one Step (Deep) finishes the Quest, Chapter, and the questline, which grants rewards too.
	 */
	struct FSaveFixture : FSaveTags, FChapterFixture
	{
		TArray<UQuestStepGateTestReward*> Rewards;
		FQuestAdvancementHold Hold;
		uint32 NextSaveId = 1;

		/** FChapterFixture with nothing wired, but with everything a save finds it by. */
		bool BuildUnwired(FAutomationTestBase& Test)
		{
			if (!FChapterFixture::Build(Test)) return false;
			for (UQuestStep* Step : { Gated, Source, Inner, Deep }) { FQuestStepGateTestAccess::SetSaveId(Step, FGuid(0, 0, 0, NextSaveId++)); }
			for (UQuest* Quest : { Chapter, Nested }) { FQuestStepGateTestAccess::SetSaveId(Quest, FGuid(0, 0, 0, NextSaveId++)); }
			return true;
		}

		/** An Add Fact node in the questline, and the key that wires to it need. */
		FName PlaceFact(const FGameplayTag Fact)
		{
			UQuestStepGateTestAddFact* Node;
			const FName Key = Place(TAG_StepGate_Questline, Node);
			FQuestStepGateTestAccess::AddFact(Node, Fact);
			return Key;
		}

		bool Build(FAutomationTestBase& Test)
		{
			using FAccess = FQuestStepGateTestAccess;
			if (!BuildUnwired(Test)) return false;

			UQuestStepGateTestAddFact *Facts, *OnDeactivated, *FromGroup;
			UQuestStepGateTestRewardNode* RewardNode;
			UQuestStepGateTestGroupSetter* Setter;
			UQuestStepGateTestGroupListener* Opened;
			UQuestStepGateTestSetBlocked* Block;
			UQuestStepGateTestClearBlocked* Unblock;
			const FName FactsKey         = Place(TAG_StepGate_Questline, Facts);
			const FName OnDeactivatedKey = Place(TAG_StepGate_Questline, OnDeactivated);
			const FName FromGroupKey     = Place(TAG_StepGate_Questline, FromGroup);
			const FName RewardKey        = Place(TAG_StepGate_Questline, RewardNode);
			const FName SetterKey        = Place(TAG_StepGate_Questline, Setter);
			const FName BlockKey         = Place(TAG_StepGate_Questline, Block);
			const FName UnblockKey       = Place(TAG_StepGate_Questline, Unblock);
			Place(TAG_StepGate_Questline, Opened);

			// Questlines that were compiled by an older version have no IDs on these two.
			FAccess::SetSaveId(Setter, FGuid());
			FAccess::SetSaveId(Opened, FGuid());

			FAccess::AddEntry(Graph.Get(), TAG_StepGate_Gated);
			FAccess::AddEntry(Graph.Get(), TAG_StepGate_Source);
			FAccess::WireOutcomeToDeactivate(Gated, TAG_StepGate_Done, TAG_StepGate_Source);
			FAccess::WireDeactivated(Source, OnDeactivatedKey);
			FAccess::AddFact(OnDeactivated, TAG_StepGate_FactC);

			FAccess::WireOutcome(Gated, TAG_StepGate_Done, FactsKey);
			FAccess::AddFact(Facts, TAG_StepGate_FactA);
			FAccess::AddFact(Facts, TAG_StepGate_DoorOpen);
			FAccess::WireForward(Facts, RewardKey);
			FAccess::AddReward(RewardNode, AddReward({ TAG_StepGate_Coin, TAG_StepGate_Coin }));
			FAccess::AddReward(RewardNode, AddReward({ TAG_StepGate_Gem }));
			FAccess::WireForward(RewardNode, SetterKey);
			FAccess::SetGroup(Setter, TAG_StepGate_Group);
			FAccess::SetGroup(Opened, TAG_StepGate_Group);
			FAccess::WireForward(Opened, FromGroupKey);
			FAccess::AddFact(FromGroup, TAG_StepGate_FactB);

			FAccess::WireOutcome(Gated, TAG_StepGate_Done, BlockKey);
			for (const FGameplayTag Tag : { TAG_StepGate_Source, TAG_StepGate_Chapter })
			{
				FAccess::AddTarget(Block, Tag);
				FAccess::AddTarget(Unblock, Tag);
			}
			FAccess::WireForward(Block, UnblockKey);
			FAccess::WireForward(Unblock, TAG_StepGate_Chapter);

			FAccess::MakeLinkedQuestline(Chapter, TAG_StepGate_Linked);
			FAccess::AddEntry(Chapter, TAG_StepGate_Inner);
			FAccess::SetObjectiveClass(Inner, UQuestStepGateTestCounter::StaticClass());
			FAccess::SetNumberOfElements(Inner, 2);
			FAccess::WireOutcome(Inner, TAG_StepGate_Done, TAG_StepGate_Nested);
			FAccess::AddEntry(Nested, TAG_StepGate_Deep);
			FAccess::WireExit(Deep, TAG_StepGate_Done, TAG_StepGate_Nested);
			FAccess::WireQuestlineExit(Nested, TAG_StepGate_Done, TAG_StepGate_Linked);
			FAccess::WireExit(Nested, TAG_StepGate_Done, TAG_StepGate_Chapter);
			FAccess::WireQuestlineExit(Chapter, TAG_StepGate_Done, TAG_StepGate_Questline);
			FAccess::AddQuestlineReward(Graph.Get(), TAG_StepGate_Done, AddReward({ TAG_StepGate_Gem }));
			FAccess::AddQuestlineReward(Graph.Get(), TAG_StepGate_Done, AddReward({ TAG_StepGate_Coin, TAG_StepGate_Gem }));
			return true;
		}

		template <typename TNode>
		FName Place(const FGameplayTag QuestTag, TNode*& OutNode)
		{
			OutNode = NewObject<TNode>(Graph.Get(), *FString::Printf(TEXT("SaveNode%u"), NextSaveId));
			FQuestStepGateTestAccess::SetSaveId(OutNode, FGuid(0, 0, 0, NextSaveId++));
			return FQuestStepGateTestAccess::AddUtility(Graph.Get(), QuestTag, OutNode);
		}
		UQuestStepGateTestReward* AddReward(const TArray<FGameplayTag>& HandsOut)
		{
			UQuestStepGateTestReward* Reward = NewObject<UQuestStepGateTestReward>(Graph.Get());
			Reward->RewardGuid = FGuid(0, 0, 1, Rewards.Num());
			Reward->HandsOut = HandsOut;
			Rewards.Add(Reward);
			return Reward;
		}

		/** What a component that registers now is told has happened already, in ListenToEverything's words. */
		TArray<FString> CaughtUp() const
		{
			TArray<FString> Told;
			for (const FGameplayTag& Tag : { TAG_StepGate_Questline, TAG_StepGate_Gated, TAG_StepGate_Source, TAG_StepGate_Chapter, TAG_StepGate_Inner,
				TAG_StepGate_Nested, TAG_StepGate_Deep })
			{
				for (const FQuestCatchUpFanout::FReconstructedEvent& Event : FQuestCatchUpFanout::ReconstructTag(Tag, Tag, WorldState, QuestState).Events)
				{
					const FString Name = StaticEnum<EQuestLifecycleEventType>()->GetNameStringByValue(static_cast<int64>(Event.EventType));
					Told.Add(UQuestStepGateTestListener::NameOf(Tag) + TEXT(" ") + (Name == TEXT("Completed") ? TEXT("Ended") : *Name));
				}
			}
			return Told;
		}

		/** Hears every quest event there is about anything here, and every fact. Subscribe before the questline starts or a save is loaded. */
		void ListenToEverything()
		{
			UQuestStepGateTestListener* Hears = Listener.Get();
			const TArray<FGameplayTag> Everything = { TAG_StepGate_Questline, TAG_StepGate_Gated, TAG_StepGate_Source, TAG_StepGate_Chapter,
				TAG_StepGate_Inner, TAG_StepGate_Nested, TAG_StepGate_Deep, TAG_StepGate_Linked };
			FollowByName(Everything);
			ListenToBlocks(Everything);
			for (const FGameplayTag& Tag : Everything)
			{
				Signals->SubscribeMessage<FQuestEntryRecordedEvent>(Tag, Hears, &UQuestStepGateTestListener::OnNamedEntryRecorded, FSignalRoutingDefaults::ExactOnly);
				Signals->SubscribeMessage<FQuestResolutionRecordedEvent>(Tag, Hears, &UQuestStepGateTestListener::OnNamedResolutionRecorded, FSignalRoutingDefaults::ExactOnly);
				Signals->SubscribeMessage<FQuestProgressEvent>(Tag, Hears, &UQuestStepGateTestListener::OnNamedProgress, FSignalRoutingDefaults::ExactOnly);
				Signals->SubscribeMessage<FQuestPrereqStatusFlippedEvent>(Tag, Hears, &UQuestStepGateTestListener::OnNamedPrereqStatusFlipped, FSignalRoutingDefaults::ExactOnly);
			}
			for (const FGameplayTag Kind : { TAG_StepGate_Coin, TAG_StepGate_Gem })
			{
				Signals->SubscribeMessage<FQuestRewardGrantedEvent>(Kind, Hears, &UQuestStepGateTestListener::OnNamedRewardGranted);
			}
			TArray<FGameplayTag> Facts = { TAG_StepGate_DoorOpen, TAG_StepGate_FactA, TAG_StepGate_FactB, TAG_StepGate_FactC };
			Facts.Append(TAG_StepGate_SavePaths, UE_ARRAY_COUNT(TAG_StepGate_SavePaths));
			for (const FGameplayTag& Tag : Everything)
			{
				for (const EQuestStateLeaf Leaf : StepGateStateLeaves) { Facts.Add(FQuestTagComposer::ResolveStateFactTag(Tag, Leaf)); }
			}
			for (const FGameplayTag& Fact : Facts)
			{
				Signals->SubscribeMessage<FWorldStateFactAddedEvent>(Fact, Hears, &UQuestStepGateTestListener::OnFactAdded, FSignalRoutingDefaults::ExactOnly);
				Signals->SubscribeMessage<FWorldStateFactRemovedEvent>(Fact, Hears, &UQuestStepGateTestListener::OnFactRemoved, FSignalRoutingDefaults::ExactOnly);
			}
		}

		/** How a Step's running objective was started, or nothing when it has none. One that has finished doesn't count. */
		TOptional<EQuestActivationProvenance> RunningSince(const UQuestStep* Step) const
		{
			const UQuestObjective* Objective = LiveObjective(Step);
			if (!Objective || Objective->HasCompleted()) return {};
			if (const UQuestStepGateTestCounter* Counter = Cast<UQuestStepGateTestCounter>(Objective)) return Counter->StartedAs;
			return CastChecked<UQuestStepGateTestObjective>(Objective)->StartedAs;
		}

		/** Everything about this game that a player or a designer could tell apart from another, one line each. */
		TArray<FString> Describe() const
		{
			TArray<FString> Lines = FQuestStepGateTestAccess::DescribeManager(Manager);
			for (const TPair<FGameplayTag, int32>& Fact : WorldState->GetAllFacts())
			{
				Lines.Add(FString::Printf(TEXT("fact %s = %d"), *Fact.Key.ToString(), Fact.Value));
			}
			for (const TPair<FGameplayTag, FQuestResolutionRecord>& Record : QuestState->GetAllResolutions())
			{
				for (int32 i = 0; i < Record.Value.History.Num(); ++i)
				{
					const FQuestResolutionEntry& Entry = Record.Value.History[i];
					Lines.Add(FString::Printf(TEXT("completed %s #%d: %s by %s, from %d"), *Record.Key.ToString(), i, *Entry.OutcomeTag.ToString(),
						*Entry.PathIdentity.ToString(), static_cast<int32>(Entry.Source)));
				}
			}
			for (const TPair<FGameplayTag, FQuestEntryRecord>& Record : QuestState->GetAllEntries())
			{
				for (int32 i = 0; i < Record.Value.History.Num(); ++i)
				{
					const FQuestEntryArrival& Entry = Record.Value.History[i];
					TArray<FString> Chain;
					for (const FGameplayTag& Origin : Entry.ActivationParamsSnapshot.OriginChain) { Chain.Add(Origin.ToString()); }
					Lines.Add(FString::Printf(TEXT("started %s #%d: arrival %d from %s with %s, how %d, through %s"), *Record.Key.ToString(), i, Entry.EntrySequence,
						*Entry.SourceQuestTag.ToString(), *Entry.IncomingOutcomeTag.ToString(), static_cast<int32>(Entry.Provenance), *FString::Join(Chain, TEXT(">"))));
				}
			}
			for (const UQuestStep* Step : { Gated, Source, Inner, Deep })
			{
				if (!RunningSince(Step).IsSet()) continue;
				const UQuestStepGateTestCounter* Counter = CounterOf(Step);
				Lines.Add(FString::Printf(TEXT("running %s, count %d"), *Step->GetContextualTag().ToString(), Counter ? Counter->GetCurrentElements() : 0));
			}
			Lines.Sort();
			return Lines;
		}
	};

	/** One thing a player or the game does. bHoldsAfter: something is held once it's done, and a load lets that go. */
	struct FPlayStep
	{
		const TCHAR* Name;
		TFunction<void(FSaveFixture&)> Do;
		bool bHoldsAfter = false;
	};

	const FPlayStep StartIt        = { TEXT("start the questline"), [](FSaveFixture& F) { FQuestStepGateTestAccess::StartQuestline(F.Manager, F.Graph.Get()); } };
	const FPlayStep FinishGated    = { TEXT("finish Gated"),        [](FSaveFixture& F) { if (auto* O = F.ObjectiveOf(F.Gated)) { O->CompleteNow(TAG_StepGate_Done); } } };
	const FPlayStep FinishDeep     = { TEXT("finish Deep"),         [](FSaveFixture& F) { if (auto* O = F.ObjectiveOf(F.Deep)) { O->CompleteNow(TAG_StepGate_Done); } } };
	const FPlayStep CountInInner   = { TEXT("count in Inner"),      [](FSaveFixture& F)
	{
		if (UQuestStepGateTestCounter* Counter = F.CounterOf(F.Inner)) { Counter->DoneTag = TAG_StepGate_Done; Counter->CountNow(); }
	} };

	const FPlayStep GiveGated      = { TEXT("give Gated"),          [](FSaveFixture& F) { F.Give(TAG_StepGate_Gated); } };
	const FPlayStep GiveDeep       = { TEXT("give Deep"),           [](FSaveFixture& F) { F.Give(TAG_StepGate_Deep); } };
	const FPlayStep OpenDoor       = { TEXT("open the door"),       [](FSaveFixture& F) { F.WorldState->AddFact(TAG_StepGate_DoorOpen); } };
	const FPlayStep CloseDoor      = { TEXT("close the door"),      [](FSaveFixture& F) { F.WorldState->RemoveFact(TAG_StepGate_DoorOpen); } };
	const FPlayStep FindKey        = { TEXT("find the key"),        [](FSaveFixture& F) { F.WorldState->AddFact(TAG_StepGate_Key); } };

	/** What a call to one of the framework's functions does. */
	FPlayStep BlockIt(const TCHAR* Name, const FGameplayTag& Tag, const bool bAlsoDeactivate = false)
	{
		return { Name, [&Tag, bAlsoDeactivate](FSaveFixture& F) { F.Block(Tag, true, bAlsoDeactivate); } };
	}
	FPlayStep UnblockIt(const TCHAR* Name, const FGameplayTag& Tag)    { return { Name, [&Tag](FSaveFixture& F) { F.ClearBlock(Tag); } }; }
	FPlayStep DeactivateIt(const TCHAR* Name, const FGameplayTag& Tag) { return { Name, [&Tag](FSaveFixture& F) { F.Deactivate(Tag); } }; }
	FPlayStep ActivateIt(const TCHAR* Name, const FGameplayTag& Tag)   { return { Name, [&Tag](FSaveFixture& F) { F.RequestActivation(Tag); } }; }
	FPlayStep ResolveIt(const TCHAR* Name, const FGameplayTag& Tag, const bool bForce = false)
	{
		return { Name, [&Tag, bForce](FSaveFixture& F) { F.Resolve(Tag, TAG_StepGate_Done, bForce); } };
	}

	/** Any difference between two lists of lines, shortest first, as one line of text. Empty when there is none. */
	FString DifferenceBetween(const TArray<FString>& Got, const TArray<FString>& Wanted)
	{
		TArray<FString> Differences;
		for (const FString& Line : Wanted) { if (!Got.Contains(Line)) { Differences.Add(TEXT("missing [") + Line + TEXT("]")); } }
		for (const FString& Line : Got) { if (!Wanted.Contains(Line)) { Differences.Add(TEXT("extra [") + Line + TEXT("]")); } }
		if (Differences.Num() > 4) { Differences.SetNum(4); Differences.Add(TEXT("...")); }
		return FString::Join(Differences, TEXT("; "));
	}

	/**
	 * Plays Steps three ways. Once without saving, to learn what should happen. Once saving inside every event and at every change to a fact,
	 * which has to change nothing. Then it loads each of those saves in a new game, plays on from there, and checks that the player can't
	 * tell: everything ends up the same, every event is heard exactly once between the two games, no reward is granted twice or lost, and
	 * an objective is told it was Restored only if it had been running. Each save goes through the same bytes a save file would.
	 *
	 * Each game that is loaded saves again, once while the first objective is brought back and once inside the first thing that happens after
	 * that. Those saves have to pass the same checks. They are loaded in two goes: a third save is made after one is applied and before its
	 * questline is restored, and that is the one it plays from. They only have the properties marked SaveGame, because some games save that way.
	 *
	 * With bCheckpoints it also goes back to each place from a save it kept in memory, in the same game, and saves before that is restored.
	 */
	void SaveEverywhere(FAutomationTestBase& Test, const FString& Case, TFunctionRef<bool(FSaveFixture&)> Prepare, const TArray<FPlayStep>& Steps,
		const bool bCheckpoints = false)
	{
		struct FSavePoint
		{
			FString Where;
			bool bSavedAfterLoading = false;   // and with only what is marked SaveGame
			int32 Step = 0;
			TArray<uint8> Bytes;
			TArray<int32> Granted;
			TArray<bool> bRunning;
			int32 HeardBefore = 0;
		};
		const auto Granted = [](const FSaveFixture& F)
		{
			TArray<int32> Times;
			for (const UQuestStepGateTestReward* Reward : F.Rewards) { Times.Add(Reward->TimesGranted()); }
			return Times;
		};

		// What a listener catches up on is asked for before the questline is registered, so there are no display names yet.
		Test.AddExpectedMessagePlain(TEXT("is not a known quest tag"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

#if WITH_EDITOR
		// Every game below registers the fixture's tags and takes them away again, and each time the editor rebuilds its whole tag tree. Once,
		// at the end, is enough.
		const FGuid SuspendToken = FGuid::NewGuid();
		UGameplayTagsManager::Get().SuspendEditorRefreshGameplayTagTree(SuspendToken);
		ON_SCOPE_EXIT { UGameplayTagsManager::Get().ResumeEditorRefreshGameplayTagTree(SuspendToken); };
#endif

		TArray<TArray<FString>> StateAfter;
		TArray<FString> Heard;
		TArray<int32> GrantedInAll;
		{
			FSaveFixture F;
			if (!Prepare(F)) return;
			F.ListenToEverything();
			for (const FPlayStep& Step : Steps) { Step.Do(F); StateAfter.Add(F.Describe()); }
			Heard = F.Listener->Sequence;
			GrantedInAll = Granted(F);
		}

		const auto Write = [](FSimpleQuestSaveSnapshot Save, const bool bOnlySaveGame)
		{
			TArray<uint8> Bytes;
			FMemoryWriter Writer(Bytes, true);
			FObjectAndNameAsStringProxyArchive Archive(Writer, false);
			Archive.ArIsSaveGame = bOnlySaveGame;
			FSimpleQuestSaveSnapshot::StaticStruct()->SerializeItem(Archive, &Save, nullptr);
			return Bytes;
		};
		const auto Load = [](const FSaveFixture& F, const TArray<uint8>& Bytes, const bool bOnlySaveGame)
		{
			FSimpleQuestSaveSnapshot Save;
			FMemoryReader Reader(Bytes, true);
			FObjectAndNameAsStringProxyArchive Archive(Reader, true);
			Archive.ArIsSaveGame = bOnlySaveGame;
			FSimpleQuestSaveSnapshot::StaticStruct()->SerializeItem(Archive, &Save, nullptr);
			F.NameItsQuestline(Save);
			USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
		};
		const auto SaveHere = [&](const FSaveFixture& F, const int32 Step, const FString& What, const bool bOnlySaveGame = false)
		{
			FSavePoint Point;
			Point.bSavedAfterLoading = bOnlySaveGame;
			Point.Bytes = Write(USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld()), bOnlySaveGame);
			Point.Where = FString::Printf(TEXT("%s, %s"), Steps[Step].Name, *What);
			Point.Step = Step;
			Point.HeardBefore = F.Listener->Sequence.Num();
			Point.Granted = Granted(F);
			for (const UQuestStep* Each : { F.Gated, F.Source, F.Inner, F.Deep }) { Point.bRunning.Add(F.RunningSince(Each).IsSet()); }
			return Point;
		};

		TArray<FSavePoint> Points;
		int32 TimesHappened = 0;
		{
			FSaveFixture F;
			if (!Prepare(F)) return;
			F.ListenToEverything();
			int32 StepNow = 0;
			F.Listener->WhateverHappens = [&](const FString& What)
			{
				++TimesHappened;
				FSavePoint Point = SaveHere(F, StepNow, What);
				if (Points.IsEmpty() || Points.Last().Bytes != Point.Bytes || Points.Last().HeardBefore != Point.HeardBefore) { Points.Add(MoveTemp(Point)); }
			};
			for (StepNow = 0; StepNow < Steps.Num(); ++StepNow)
			{
				Steps[StepNow].Do(F);
				const FString Difference = DifferenceBetween(F.Describe(), StateAfter[StepNow]);
				Test.TestEqual(*FString::Printf(TEXT("%s: what saving changed by the end of '%s'"), *Case, Steps[StepNow].Name), Difference, FString());

				// An ordinary save, with nothing under way. Twice, so it is restored in both of the ways there are.
				for (int32 i = 0; i < 2; ++i) { Points.Add(SaveHere(F, StepNow, TEXT("done"))); }
			}
			F.Listener->WhateverHappens = nullptr;
			Test.TestEqual(*(Case + TEXT(": what was heard while saving")), F.Listener->SequenceText(), FString::Join(Heard, TEXT(", ")));
		}
		Test.TestTrue(*FString::Printf(TEXT("%s: saved at enough places to mean something (%d)"), *Case, Points.Num()), Points.Num() >= Steps.Num());

		for (int32 GoBackTo = 0; bCheckpoints && GoBackTo < TimesHappened; ++GoBackTo)
		{
			FSaveFixture F;
			if (!Prepare(F)) return;
			F.ListenToEverything();
			FSavePoint Point;
			FSimpleQuestSaveSnapshot Kept;
			int32 Happened = 0;
			int32 StepNow = 0;
			F.Listener->WhateverHappens = [&](const FString& What)
			{
				if (Happened++ != GoBackTo) return;
				Point = SaveHere(F, StepNow, What + TEXT(", kept in memory, and gone back to"));
				Kept = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld());
			};
			for (; StepNow < Steps.Num() && Happened <= GoBackTo; ++StepNow) { Steps[StepNow].Do(F); }
			F.Listener->WhateverHappens = nullptr;
			USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Kept, false);
			Point.Bytes = Write(USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld()), false);
			Points.Add(MoveTemp(Point));
		}

		TArray<FString> Failures;
		int32 PointsFailed = 0;
		for (int32 PointIndex = 0; PointIndex < Points.Num(); ++PointIndex)
		{
			const FSavePoint Point = Points[PointIndex];   // a copy, because more are added below
			FSaveFixture F;
			if (!Prepare(F)) return;
			F.ListenToEverything();
			int32 StepNow = Point.Step;
			const auto SaveAgain = [&](const FString& What) -> FSavePoint&
			{
				FSavePoint Again = SaveHere(F, StepNow, FString::Printf(TEXT("%s, loaded, and saved %s"), *Point.Where, *What), true);
				Again.HeardBefore += Point.HeardBefore;
				for (int32 i = 0; i < Again.Granted.Num(); ++i) { Again.Granted[i] += Point.Granted[i]; }
				return Points.Add_GetRef(MoveTemp(Again));
			};
			bool bSaved = Point.bSavedAfterLoading;
			F.Listener->WhateverHappens = [&](const FString& What)
			{
				if (bSaved) return;
				bSaved = true;
				SaveAgain(TEXT("at ") + What);
			};
			bool bSavedWhileRestoring = Point.bSavedAfterLoading;
			UQuestStepGateTestObjective::WhenRestored = [&]()
			{
				if (bSavedWhileRestoring) return;
				bSavedWhileRestoring = true;
				SaveAgain(TEXT("while it was being restored")).bRunning = Point.bRunning;   // the others are still to be brought back
			};
			ON_SCOPE_EXIT { UQuestStepGateTestObjective::WhenRestored = nullptr; };

			Load(F, Point.Bytes, Point.bSavedAfterLoading);
			if (Point.bSavedAfterLoading) { Load(F, Write(USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld()), true), true); }

			// A component can register before its questline is restored. What it catches up on and what it then hears must not overlap, and
			// between them they have to be everything it would catch up on afterward.
			TArray<FString> Wrong;
			const TArray<FString> CaughtUp = F.CaughtUp();
			if (PointIndex % 2 == 0) { F.Restore(); }   // the two ways a game can do it
			else { USimpleQuestBlueprintLibrary::RestoreQuestGraphs(F.World.GetTestWorld()); }
			TArray<FString> HeardBefore(Heard.GetData(), FMath::Min(Point.HeardBefore, Heard.Num()));
			for (const FString& Told : CaughtUp)
			{
				// A quest that Resolve Quest completed as it was activated never published STARTED, but catch-up says it did. That is about its
				// last run, so it isn't the STARTED that is still to come.
				FString Quest;
				if (Told.Split(TEXT(" Started"), &Quest, nullptr) && HeardBefore.Contains(Quest + TEXT(" Ended"))) continue;
				if (F.Listener->Sequence.Contains(Told) && !HeardBefore.Contains(Told)) { Wrong.Add(TEXT("a late listener hears this twice: ") + Told); }
			}
			for (const FString& Told : F.CaughtUp())
			{
				// Not ACTIVATED, which goes out before there is any fact to catch up on. Nor STARTED, which a quest that is resolved as it is
				// activated never publishes.
				if (Told.EndsWith(TEXT("Activated")) || Told.EndsWith(TEXT("Started"))) continue;
				if (!CaughtUp.Contains(Told) && !F.Listener->Sequence.Contains(Told)) { Wrong.Add(TEXT("a late listener never hears this: ") + Told); }
			}

			const UQuestStep* const EveryStep[] = { F.Gated, F.Source, F.Inner, F.Deep };
			for (int32 i = 0; i < UE_ARRAY_COUNT(EveryStep); ++i)
			{
				const TOptional<EQuestActivationProvenance> StartedAs = F.RunningSince(EveryStep[i]);
				if (StartedAs.IsSet() && (StartedAs.GetValue() == EQuestActivationProvenance::Restored) != Point.bRunning[i])
				{
					Wrong.Add(FString::Printf(TEXT("%s's objective was%s running, and is told otherwise"), *EveryStep[i]->GetContextualTag().ToString(), Point.bRunning[i] ? TEXT("") : TEXT("n't")));
				}
			}
			if (!Steps[Point.Step].bHoldsAfter)
			{
				const FString Difference = DifferenceBetween(F.Describe(), StateAfter[Point.Step]);
				if (!Difference.IsEmpty()) { Wrong.Add(TEXT("once loaded: ") + Difference); }
			}
			for (StepNow = Point.Step + 1; StepNow < Steps.Num(); ++StepNow) { Steps[StepNow].Do(F); }
			const FString Difference = DifferenceBetween(F.Describe(), StateAfter.Last());
			if (!Difference.IsEmpty()) { Wrong.Add(TEXT("in the end: ") + Difference); }

			TArray<FString> HeardInBoth(Heard.GetData(), FMath::Min(Point.HeardBefore, Heard.Num()));
			HeardInBoth.Append(F.Listener->Sequence);
			if (HeardInBoth != Heard)
			{
				int32 At = 0;
				while (At < HeardInBoth.Num() && At < Heard.Num() && HeardInBoth[At] == Heard[At]) { ++At; }
				Wrong.Add(FString::Printf(TEXT("heard %d events instead of %d, and #%d is '%s' instead of '%s'"), HeardInBoth.Num(), Heard.Num(), At,
					HeardInBoth.IsValidIndex(At) ? *HeardInBoth[At] : TEXT("nothing"), Heard.IsValidIndex(At) ? *Heard[At] : TEXT("nothing")));
			}
			const TArray<int32> GrantedAfter = Granted(F);
			for (int32 i = 0; i < GrantedAfter.Num(); ++i)
			{
				const int32 InBoth = Point.Granted[i] + GrantedAfter[i];
				if (InBoth != GrantedInAll[i]) { Wrong.Add(FString::Printf(TEXT("reward %d was granted %d times instead of %d"), i, InBoth, GrantedInAll[i])); }
			}
			if (Wrong.IsEmpty()) continue;
			++PointsFailed;
			if (Failures.Num() < 40) { Failures.Add(FString::Printf(TEXT("%s: saved at %s: %s"), *Case, *Point.Where, *FString::Join(Wrong, TEXT(" | ")))); }
		}
		for (const FString& Failure : Failures) { Test.AddError(Failure); }
		if (PointsFailed > 0) { Test.AddError(FString::Printf(TEXT("%s: %d of %d saves didn't carry on as if nothing had happened"), *Case, PointsFailed, Points.Num())); }
		else { Test.AddInfo(FString::Printf(TEXT("%s: %d saves, all carried on as if nothing had happened"), *Case, Points.Num())); }
	}

	/**
	 * A Quest that loops back to itself while its start still has something to start. Chapter starts Inner and then Nested, and Chapter's
	 * own outcome is wired back to Chapter. Inner's objective finds its work already done the first time and completes as it starts, as
	 * one that checks for something the player already has does. That completes Chapter, which starts again and starts both. The first
	 * run still has Nested to start.
	 */
	bool BuildLoopedChapter(FAutomationTestBase& Test, FSaveFixture& F)
	{
		using FAccess = FQuestStepGateTestAccess;
		if (!F.BuildUnwired(Test)) return false;
		for (UQuestStep* Step : { F.Inner, F.Deep }) { FAccess::SetResettable(Step, true); }
		for (UQuest* Quest : { F.Chapter, F.Nested }) { FAccess::SetResettable(Quest, true); }
		FAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Chapter);
		FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		FAccess::WireExit(F.Inner, TAG_StepGate_Done, TAG_StepGate_Chapter);
		FAccess::WireOutcome(F.Chapter, TAG_StepGate_Done, TAG_StepGate_Chapter);

		// Which start this is comes from Inner's history, which a save keeps, so a game that is loaded part way does the same.
		UQuestStepGateTestObjective::WhenStarted = [&F](UQuestStepGateTestObjective& Objective)
		{
			const bool bIsInners = Objective.GetOwningStepTag() == TAG_StepGate_Inner;
			if (bIsInners && F.StartsOf(TAG_StepGate_Inner) == 1) { Objective.CompleteNow(TAG_StepGate_Done); }
		};
		return true;
	}
}

/** A game saved anywhere carries on exactly where it was, even from the middle of everything a completion leads to. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_SaveAnywhere, "SimpleQuest.SaveAnywhere.PlayedThrough", QuestStepGateTest::Flags)
bool FQuestStepGate_SaveAnywhere::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	SaveEverywhere(*this, TEXT("played through"), [this](FSaveFixture& F) { return F.Build(*this); },
		{ StartIt, FinishGated, CountInInner, CountInInner, FinishDeep }, true);
	return true;
}

/** A PROGRESS that reached the count finishes the objective after a load only if it would have without one. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_SaveAnywhereCountChanged, "SimpleQuest.SaveAnywhere.CountThatChanged", QuestStepGateTest::Flags)
bool FQuestStepGate_SaveAnywhereCountChanged::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	// The objective that was running when the Step was started again still tries to finish.
	AddExpectedMessagePlain(TEXT("was released by its owning Step"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	const auto Check = [this](const TCHAR* What, TFunctionRef<void(FSaveFixture&)> Change)
	{
		FSimpleQuestSaveSnapshot Save;
		TArray<FString> WithoutLoading;
		{
			FSaveFixture F;
			if (!F.Build(*this)) return;
			F.ListenToEverything();
			for (const FPlayStep& Step : { StartIt, FinishGated, CountInInner }) { Step.Do(F); }
			F.Listener->Answers.Add(TEXT("Inner Progress"), [&]()
			{
				Change(F);
				Save = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld());
			});
			CountInInner.Do(F);
			TestTrue(*FString::Printf(TEXT("%s: Inner is still running"), What), F.RunningSince(F.Inner).IsSet());
			WithoutLoading = F.Describe();
		}
		FSaveFixture F;
		if (!F.Build(*this)) return;
		F.NameItsQuestline(Save);
		USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
		F.Restore();
		TestEqual(*FString::Printf(TEXT("%s: what differs once loaded"), What), DifferenceBetween(F.Describe(), WithoutLoading), FString());
	};
	Check(TEXT("a handler lowers the count"), [](FSaveFixture& F) { F.CounterOf(F.Inner)->SetCurrentElements(1); });
	Check(TEXT("a handler starts the Step again"), [](FSaveFixture& F) { F.Deactivate(TAG_StepGate_Inner); F.RequestActivation(TAG_StepGate_Inner); });
	return true;
}

/** What is left to do can reach another questline, through an Activation Group for one, so a load carries on once they are all back. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_SaveAnywhereOtherQuestline, "SimpleQuest.SaveAnywhere.ReachesAnotherQuestline", QuestStepGateTest::Flags)
bool FQuestStepGate_SaveAnywhereOtherQuestline::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;
	AddExpectedMessagePlain(TEXT("no compiled identity tag"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);   // the other one has no tag

	// Another questline, where the group that opens once Gated is done adds the Key fact.
	const auto BuildAnother = []()
	{
		TStrongObjectPtr<UQuestlineGraph> Another(NewObject<UQuestlineGraph>());
		UQuestStepGateTestGroupListener* Opened = NewObject<UQuestStepGateTestGroupListener>(Another.Get(), TEXT("Opened"));
		UQuestStepGateTestAddFact* Key = NewObject<UQuestStepGateTestAddFact>(Another.Get(), TEXT("Key"));
		FAccess::AddUtility(Another.Get(), TAG_StepGate_Questline, Opened);
		FAccess::SetGroup(Opened, TAG_StepGate_Group);
		FAccess::WireForward(Opened, FAccess::AddUtility(Another.Get(), TAG_StepGate_Questline, Key));
		FAccess::AddFact(Key, TAG_StepGate_Key);
		return Another;
	};
	FSimpleQuestSaveSnapshot Save;
	{
		FSaveFixture F;
		if (!F.Build(*this)) return false;
		const TStrongObjectPtr<UQuestlineGraph> Another = BuildAnother();
		FAccess::Register(F.Manager, Another.Get());
		F.ListenToEverything();
		F.Listener->Answers.Add(TEXT("Gated Ended"), [&]() { Save = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld()); });
		StartIt.Do(F);
		FinishGated.Do(F);
		TestTrue(TEXT("the other questline adds its fact in play"), F.WorldState->HasFact(TAG_StepGate_Key));
	}
	FSaveFixture F;
	if (!F.Build(*this)) return false;
	const TStrongObjectPtr<UQuestlineGraph> Another = BuildAnother();
	F.NameItsQuestline(Save);
	Save.ActiveGraphs.Add(FSoftObjectPath(Another.Get()));
	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
	TestFalse(TEXT("the fact was there already when the game was saved"), F.WorldState->HasFact(TAG_StepGate_Key));
	USimpleQuestBlueprintLibrary::RestoreQuestGraphs(F.World.GetTestWorld());
	TestTrue(TEXT("the other questline adds its fact after a load"), F.WorldState->HasFact(TAG_StepGate_Key));
	return true;
}

/** Another load in the middle of a load, or in the middle of an event, leaves nothing of what it replaced. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_SaveAnywhereLoadInLoad, "SimpleQuest.SaveAnywhere.LoadDuringALoad", QuestStepGateTest::Flags)
bool FQuestStepGate_SaveAnywhereLoadInLoad::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FSimpleQuestSaveSnapshot Save;
	{
		FSaveFixture F;
		if (!F.Build(*this)) return false;
		StartIt.Do(F);
		Save = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld());
	}
	{
		FSaveFixture F;
		if (!F.Build(*this)) return false;
		const TStrongObjectPtr<UQuestlineGraph> Another(NewObject<UQuestlineGraph>());
		AddExpectedMessagePlain(TEXT("no compiled identity tag"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);   // it is empty
		F.NameItsQuestline(Save);
		Save.ActiveGraphs.Add(FSoftObjectPath(Another.Get()));
		const auto Load = [&]() { USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false); };
		int32 Restored = 0;
		UQuestStepGateTestObjective::WhenRestored = [&]() { if (++Restored == 1) { Load(); } };
		ON_SCOPE_EXIT { UQuestStepGateTestObjective::WhenRestored = nullptr; };

		Load();
		USimpleQuestBlueprintLibrary::RestoreQuestGraphs(F.World.GetTestWorld());
		TestEqual(TEXT("objectives brought back before the second load took over"), Restored, 1);
		TestFalse(TEXT("Gated runs before the second load is restored"), F.RunningSince(F.Gated).IsSet());
		TestFalse(TEXT("Source runs before the second load is restored"), F.RunningSince(F.Source).IsSet());
		TestEqual(TEXT("questlines the second load still has to restore"), FQuestStepGateTestAccess::QuestlinesToRestore(F.Manager), 2);

		USimpleQuestBlueprintLibrary::RestoreQuestGraphs(F.World.GetTestWorld());
		TestTrue(TEXT("Gated runs once it is"), F.RunningSince(F.Gated).IsSet());
		TestTrue(TEXT("Source runs once it is"), F.RunningSince(F.Source).IsSet());
	}
	{
		FSaveFixture F;
		if (!F.Build(*this)) return false;
		F.ListenToEverything();
		F.NameItsQuestline(Save);
		TArray<FString> CaughtUp;
		AddExpectedMessagePlain(TEXT("is not a known quest tag"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		F.Listener->Answers.Add(TEXT("Gated Activated"), [&]()
		{
			USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
			CaughtUp = F.CaughtUp();
		});
		StartIt.Do(F);
		TestTrue(TEXT("a listener that registers after a load inside ACTIVATED is told that Gated has started"), CaughtUp.Contains(TEXT("Gated Started")));
	}
	return true;
}

/** A save from before saves had a to-do list loads as it always did, and the game can be finished from there. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_SaveAnywhereOldSaves, "SimpleQuest.SaveAnywhere.OldSavesStillLoad", QuestStepGateTest::Flags)
bool FQuestStepGate_SaveAnywhereOldSaves::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	const TArray<FPlayStep> Steps = { StartIt, FinishGated, CountInInner, CountInInner, FinishDeep };
	for (int32 SaveAfter = 0; SaveAfter < Steps.Num(); ++SaveAfter)
	{
		FSimpleQuestSaveSnapshot Save;
		TArray<FString> InTheEnd;
		{
			FSaveFixture F;
			if (!F.Build(*this)) return false;
			for (int32 i = 0; i < Steps.Num(); ++i)
			{
				Steps[i].Do(F);
				if (i == SaveAfter) { Save = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld()); }
			}
			InTheEnd = F.Describe();
		}
		Save.ToDo = FQuestToDoList();   // what a save that doesn't have the field loads as

		FSaveFixture F;
		if (!F.Build(*this)) return false;
		F.NameItsQuestline(Save);
		USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
		F.Restore();
		for (int32 i = SaveAfter + 1; i < Steps.Num(); ++i) { Steps[i].Do(F); }
		TestEqual(*FString::Printf(TEXT("what differs in the end, saved after '%s' (%d)"), Steps[SaveAfter].Name, SaveAfter), DifferenceBetween(F.Describe(), InTheEnd), FString());
	}
	return true;
}

/** The same with a hold on what Gated leads to, which a load lets go of, and with quests that wait for a Giver. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_SaveAnywhereHeld, "SimpleQuest.SaveAnywhere.HeldAndOffered", QuestStepGateTest::Flags)
bool FQuestStepGate_SaveAnywhereHeld::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	const FPlayStep HoldGated   = { TEXT("hold Gated"),   [](FSaveFixture& F) { F.Hold = FAccess::Hold(F.Manager, TAG_StepGate_Gated); }, true };
	const FPlayStep FinishHeld  = { TEXT("finish Gated"), FinishGated.Do, true };
	const FPlayStep ReleaseGated = { TEXT("release Gated"), [](FSaveFixture& F) { FAccess::Release(F.Manager, F.Hold); } };
	SaveEverywhere(*this, TEXT("held"), [this](FSaveFixture& F) { return F.Build(*this); },
		{ StartIt, HoldGated, FinishHeld, ReleaseGated, CountInInner, CountInInner, FinishDeep });

	SaveEverywhere(*this, TEXT("offered"), [this](FSaveFixture& F)
	{
		if (!F.Build(*this)) return false;
		FAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		for (const FGameplayTag& Tag : { TAG_StepGate_Gated, TAG_StepGate_Deep })
		{
			F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(Tag));
		}
		return true;
	},
		{ StartIt, OpenDoor, CloseDoor, OpenDoor, BlockIt(TEXT("block Gated"), TAG_StepGate_Gated), UnblockIt(TEXT("unblock Gated"), TAG_StepGate_Gated),
			GiveGated, FinishGated, CountInInner, CountInInner, GiveDeep, FinishDeep });
	return true;
}

/** The same when something ends a quest from outside: Resolve Quest, Deactivate Quest, Set Blocked, and End Questline Run. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_SaveAnywhereEnded, "SimpleQuest.SaveAnywhere.EndedFromOutside", QuestStepGateTest::Flags)
bool FQuestStepGate_SaveAnywhereEnded::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	// Every way a quest here can be deactivated leads somewhere.
	const auto BuildWired = [this](FSaveFixture& F)
	{
		if (!F.Build(*this)) return false;
		FAccess::WireDeactivated(F.Chapter, F.PlaceFact(TAG_StepGate_Key));
		FAccess::WireDeactivated(F.Inner, F.PlaceFact(TAG_StepGate_FactB));
		FAccess::WireDeactivated(F.Deep, F.PlaceFact(TAG_StepGate_FactC));
		FAccess::WireDeactivatedToDeactivate(F.Deep, TAG_StepGate_Nested);
		FAccess::WireEntryDeactivated(F.Graph.Get(), F.PlaceFact(TAG_StepGate_FactA));
		FAccess::WireEntryDeactivatedToDeactivate(F.Graph.Get(), TAG_StepGate_Chapter);
		return true;
	};
	const FPlayStep EndRun = { TEXT("end the run"), [](FSaveFixture& F) { FAccess::EndQuestlineRun(F.Manager, F.Graph.Get()); } };

	SaveEverywhere(*this, TEXT("Chapter resolved"), BuildWired,
		{ StartIt, FinishGated, CountInInner, ResolveIt(TEXT("resolve Chapter"), TAG_StepGate_Chapter) });
	SaveEverywhere(*this, TEXT("resolved before it was active"), BuildWired,
		{ ResolveIt(TEXT("resolve Nested"), TAG_StepGate_Nested), StartIt, FinishGated, CountInInner, CountInInner });
	SaveEverywhere(*this, TEXT("forced"), BuildWired, { StartIt, ResolveIt(TEXT("force Chapter"), TAG_StepGate_Chapter, true), FinishGated });
	SaveEverywhere(*this, TEXT("deactivated"), BuildWired,
		{ StartIt, FinishGated, CountInInner, CountInInner, DeactivateIt(TEXT("deactivate Deep"), TAG_StepGate_Deep),
			ActivateIt(TEXT("activate Inner"), TAG_StepGate_Inner), DeactivateIt(TEXT("deactivate the questline"), TAG_StepGate_Questline) });
	SaveEverywhere(*this, TEXT("blocked and deactivated"), BuildWired,
		{ StartIt, FinishGated, BlockIt(TEXT("block Chapter"), TAG_StepGate_Chapter, true), UnblockIt(TEXT("unblock Chapter"), TAG_StepGate_Chapter),
			ActivateIt(TEXT("activate Chapter"), TAG_StepGate_Chapter) });
	SaveEverywhere(*this, TEXT("run ended"), BuildWired, { StartIt, FinishGated, CountInInner, CountInInner, EndRun });
	return true;
}

/** The same with quests and completions that wait on prerequisites or a block, two ways into one quest, and a quest that is replayed. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_SaveAnywhereWaiting, "SimpleQuest.SaveAnywhere.WaitingAndReplayed", QuestStepGateTest::Flags)
bool FQuestStepGate_SaveAnywhereWaiting::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	SaveEverywhere(*this, TEXT("waiting"), [this](FSaveFixture& F)
	{
		if (!F.Build(*this)) return false;
		FAccess::SetGateMode(F.Gated, EPrerequisiteGateMode::GatesCompletion);
		FAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		FAccess::Prerequisites(F.Nested).AddFactLeaf(TAG_StepGate_Key);
		return true;
	},
		{ StartIt, FinishGated, BlockIt(TEXT("block Gated"), TAG_StepGate_Gated), OpenDoor, UnblockIt(TEXT("unblock Gated"), TAG_StepGate_Gated),
			CountInInner, CountInInner, BlockIt(TEXT("block Nested"), TAG_StepGate_Nested), FindKey, UnblockIt(TEXT("unblock Nested"), TAG_StepGate_Nested),
			FinishDeep });

	// Gated and Source each lead to Chapter, and to different parts of it, while it waits for the key. Gated also meets the prerequisites of a
	// Prereq Gate and leads to that gate, which has to let it through once.
	const FPlayStep FinishSource = { TEXT("finish Source"), [](FSaveFixture& F) { if (auto* O = F.ObjectiveOf(F.Source)) { O->CompleteNow(TAG_StepGate_Done); } } };
	SaveEverywhere(*this, TEXT("two ways in"), [this](FSaveFixture& F)
	{
		if (!F.BuildUnwired(*this)) return false;
		FAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		FAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Source);
		FAccess::Prerequisites(F.Chapter).AddFactLeaf(TAG_StepGate_Key);
		FAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Chapter);
		FAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Chapter);
		FAccess::AddEntryFrom(F.Chapter, TAG_StepGate_Gated, TAG_StepGate_Done, TAG_StepGate_Inner);
		FAccess::AddEntryFrom(F.Chapter, TAG_StepGate_Source, TAG_StepGate_Done, TAG_StepGate_Nested);
		FAccess::AddEntry(F.Nested, TAG_StepGate_Deep);

		UQuestStepGateTestGate* Gate;
		const FName GateKey = F.Place(TAG_StepGate_Questline, Gate);
		FAccess::Prerequisites(Gate).AddPathLeaf(TAG_StepGate_Gated.GetTagName(), TAG_StepGate_Done.GetTagName());
		FAccess::WireForward(Gate, F.PlaceFact(TAG_StepGate_FactA));
		FAccess::AddEntry(F.Graph.Get(), GateKey);
		FAccess::WireOutcome(F.Gated, TAG_StepGate_Done, GateKey);
		return true;
	},
		{ StartIt, FinishGated, FinishSource, FindKey, FinishDeep });

	SaveEverywhere(*this, TEXT("replayed"), [this](FSaveFixture& F)
	{
		if (!F.Build(*this)) return false;
		for (UQuestStep* Step : { F.Gated, F.Inner, F.Deep }) { FAccess::SetResettable(Step, true); }
		for (UQuest* Quest : { F.Chapter, F.Nested }) { FAccess::SetResettable(Quest, true); }
		return true;
	},
		{ StartIt, FinishGated, CountInInner, CountInInner, FinishDeep, ActivateIt(TEXT("activate Gated again"), TAG_StepGate_Gated), FinishGated,
			CountInInner, CountInInner, FinishDeep });

	// Two wires bring Gated's completion to a Prerequisite Gate, one of them by way of another node, and the gate leads into Chapter. A
	// save between the two has to say the gate already passed that completion on, or the load passes it on again and Chapter is entered twice.
	SaveEverywhere(*this, TEXT("two wires to a gate"), [this](FSaveFixture& F)
	{
		if (!F.BuildUnwired(*this)) return false;
		FAccess::SetAuthoredId(F.Gated, FGuid(0x51, 0x52, 0x53, 0x54));   // the same in the game that loads, as a compiled Step's is
		FAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);

		UQuestStepGateTestGate* Gate;
		UQuestStepGateTestUtility* Through;
		const FName GateKey = F.Place(TAG_StepGate_Questline, Gate);
		const FName ThroughKey = F.Place(TAG_StepGate_Questline, Through);
		FAccess::WireForward(Gate, TAG_StepGate_Chapter);
		FAccess::WireForward(Through, GateKey);
		FAccess::WireOutcome(F.Gated, TAG_StepGate_Done, GateKey);
		FAccess::WireOutcome(F.Gated, TAG_StepGate_Done, ThroughKey);
		return true;
	},
		{ StartIt, FinishGated });

	// A Quest that completes and starts again while its first start still has something to start. See BuildLoopedChapter.
	ON_SCOPE_EXIT { UQuestStepGateTestObjective::WhenStarted = nullptr; };
	SaveEverywhere(*this, TEXT("looped while it starts"), [this](FSaveFixture& F) { return BuildLoopedChapter(*this, F); },
		{ StartIt, FinishDeep });
	return true;
}


namespace QuestStepGateTest
{
	/** A second game: its own game instance, quest manager, catalog, and facts. It shares only the questline asset with a fixture's. */
	struct FSecondGame
	{
		FBareTestWorld World;
		UQuestManagerSubsystem* Manager = nullptr;
		UQuestStateSubsystem* QuestState = nullptr;
		UWorldStateSubsystem* WorldState = nullptr;

		bool Build(FAutomationTestBase& Test)
		{
			World.Create();
			UGameInstance* GameInstance = World.GetTestWorld()->GetGameInstance();
			if (!Test.TestNotNull(TEXT("the second game's game instance"), GameInstance)) return false;
			Manager    = GameInstance->GetSubsystem<UQuestManagerSubsystem>();
			QuestState = GameInstance->GetSubsystem<UQuestStateSubsystem>();
			WorldState = GameInstance->GetSubsystem<UWorldStateSubsystem>();
			return Test.TestNotNull(TEXT("the second game's quest manager"), Manager)
				&& Test.TestNotNull(TEXT("the second game's quest catalog"), QuestState)
				&& Test.TestNotNull(TEXT("the second game's world state"), WorldState);
		}
	};

	/** What the quest catalog says about each of these tags, one line each, for a test that compares two games. */
	TArray<FString> ReadCatalog(const UQuestStateSubsystem* QuestState, const TArray<FGameplayTag>& Tags)
	{
		const auto Join = [](TArray<FGameplayTag> In)
		{
			In.Sort([](const FGameplayTag& A, const FGameplayTag& B) { return A.GetTagName().LexicalLess(B.GetTagName()); });
			return FString::JoinBy(In, TEXT(","), [](const FGameplayTag& Tag) { return Tag.ToString(); });
		};
		TArray<FString> Lines;
		for (const FGameplayTag& Tag : Tags)
		{
			// The catalog warns when asked for the name of a tag it doesn't know, so only a known tag is asked.
			const bool bKnown = QuestState->IsKnownQuestTag(Tag);
			const FString Name = bKnown ? QuestState->GetDisplayName(Tag).ToString() : FString();
			const FString Description = bKnown ? QuestState->GetDisplayDescription(Tag).ToString() : FString();
			Lines.Add(FString::Printf(
				TEXT("known=%d container=%d stands-for=[%s] also-called=[%s] places=%s inside-it=[%s] name='%s' description='%s' order=%d/%d/%d"),
				bKnown, QuestState->IsContainerTag(Tag), *Join(QuestState->ResolveCanonicalTags(Tag)),
				*Join(QuestState->GetAssetScopedAliasTagsForCanonical(Tag)), *QuestState->GetPlacementIdentityForCanonical(Tag).ToString(),
				*Join(QuestState->GetChildQuestTags(Tag)), *Name, *Description, QuestState->GetOrderBias(Tag),
				QuestState->GetAuthoredPosition(Tag), QuestState->GetAuthoredSubtreeEnd(Tag)));
		}
		return Lines;
	}
}

/**
 * A game that only describes a questline has the same catalog as a game that registers it. A network client is the first kind: the
 * server runs the questline, and the client has to know what its quests are in order to show them.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCatalog_DescribedReadsLikeRegistered,
	"SimpleQuest.Catalog.ADescribedQuestlineReadsLikeARegisteredOne", QuestStepGateTest::Flags)
bool FQuestCatalog_DescribedReadsLikeRegistered::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	// Two questlines, because one tag can't be both: in the first, Gated and Source share a tag, as two copies of one Step do. In the
	// second, Chapter is a Linked Questline that places the questline with that tag.
	for (const bool bChapterPlacesAQuestline : { false, true })
	{
		const TCHAR* Case = bChapterPlacesAQuestline ? TEXT("a placed questline") : TEXT("a shared tag");
		const auto Label = [Case](const FString& Claim) { return FString::Printf(TEXT("%s: %s"), Case, *Claim); };

		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FAccess::SetDisplay(F.Graph.Get(), INVTEXT("The Fixture"), INVTEXT("A questline built in code."));
		FAccess::SetDisplay(F.Gated, INVTEXT("Open the gate"), INVTEXT("It is shut."));
		FAccess::SetDisplay(F.Chapter, INVTEXT("Chapter One"), INVTEXT("Where it starts."));
		FAccess::SetOrder(F.Gated, 3, 1, 1);
		FAccess::SetOrder(F.Source, 0, 2, 2);
		FAccess::SetOrder(F.Chapter, -2, 3, 6);
		FAccess::SetOrder(F.Inner, 0, 4, 4);
		FAccess::SetOrder(F.Nested, 0, 5, 6);
		FAccess::SetOrder(F.Deep, 7, 6, 6);
		UQuestStepGateTestUtility* Utility;
		F.AddUtility(TAG_StepGate_Questline, Utility);   // has no tag, so neither game's catalog lists it
		if (bChapterPlacesAQuestline)
		{
			FAccess::MakeLinkedQuestline(F.Chapter, TAG_StepGate_Linked);
		}
		else
		{
			FAccess::ShareTag(F.Graph.Get(), TAG_StepGate_Gated, TAG_StepGate_Linked);
			FAccess::ShareTag(F.Graph.Get(), TAG_StepGate_Source, TAG_StepGate_Linked);
		}
		const TArray<FGameplayTag> Tags = { TAG_StepGate_Questline, TAG_StepGate_Gated, TAG_StepGate_Source, TAG_StepGate_Chapter,
			TAG_StepGate_Inner, TAG_StepGate_Nested, TAG_StepGate_Deep, TAG_StepGate_Linked };

		// The first game describes the questline before any game has registered it, as a client in its own process does.
		if (!TestFalse(*Label(TEXT("the first game's catalog knows Gated before the questline is described")),
			F.QuestState->IsKnownQuestTag(TAG_StepGate_Gated)))
		{
			return false;
		}
		FAccess::Describe(F.Manager, F.Graph.Get());
		const TArray<FString> Described = ReadCatalog(F.QuestState, Tags);

		FSecondGame Second;
		if (!Second.Build(*this)) return false;
		FAccess::Register(Second.Manager, F.Graph.Get());
		const TArray<FString> Registered = ReadCatalog(Second.QuestState, Tags);

		// Detector check: the registered game's catalog has to hold something of each kind, or the comparison below matches two blanks.
		const UQuestStateSubsystem* Reference = Second.QuestState;
		bool bReferenceIsFull = TestTrue(*Label(TEXT("the registered game knows Deep")), Reference->IsKnownQuestTag(TAG_StepGate_Deep));
		bReferenceIsFull &= TestTrue(*Label(TEXT("the registered game knows the questline")), Reference->IsKnownQuestTag(TAG_StepGate_Questline));
		bReferenceIsFull &= TestTrue(*Label(TEXT("the registered game has Chapter as a container")), Reference->IsContainerTag(TAG_StepGate_Chapter));
		bReferenceIsFull &= TestFalse(*Label(TEXT("the registered game has Gated as a container")), Reference->IsContainerTag(TAG_StepGate_Gated));
		bReferenceIsFull &= TestEqual(*Label(TEXT("the registered game's name for Gated")),
			Reference->GetDisplayName(TAG_StepGate_Gated).ToString(), FString(TEXT("Open the gate")));
		bReferenceIsFull &= TestEqual(*Label(TEXT("the registered game's name for the questline")),
			Reference->GetDisplayName(TAG_StepGate_Questline).ToString(), FString(TEXT("The Fixture")));
		bReferenceIsFull &= TestEqual(*Label(TEXT("the registered game's order bias for Deep")), Reference->GetOrderBias(TAG_StepGate_Deep), 7);
		bReferenceIsFull &= TestEqual(*Label(TEXT("the registered game's position for Chapter")),
			Reference->GetAuthoredPosition(TAG_StepGate_Chapter), 3);
		if (bChapterPlacesAQuestline)
		{
			bReferenceIsFull &= TestEqual(*Label(TEXT("the questline the registered game has Chapter placing")),
				Reference->GetPlacementIdentityForCanonical(TAG_StepGate_Chapter).ToString(), TAG_StepGate_Linked.ToString());
		}
		else
		{
			const TArray<FGameplayTag> StandsFor = Reference->ResolveCanonicalTags(TAG_StepGate_Linked);
			bReferenceIsFull &= TestTrue(*Label(TEXT("the registered game has the shared tag standing for both Gated and Source")),
				StandsFor.Contains(TAG_StepGate_Gated) && StandsFor.Contains(TAG_StepGate_Source));
		}
		if (!bReferenceIsFull) return false;

		for (int32 Index = 0; Index < Tags.Num(); ++Index)
		{
			TestEqual(*Label(FString::Printf(TEXT("what the described game's catalog says about %s"), *Tags[Index].ToString())),
				Described[Index], Registered[Index]);
		}
	}
	return true;
}

/** Describing a questline leaves its nodes as they were, and the manager registers none of them. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCatalog_DescribingRegistersNothing,
	"SimpleQuest.Catalog.DescribingAQuestlineRegistersNothing", QuestStepGateTest::Flags)
bool FQuestCatalog_DescribingRegistersNothing::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture F;
	if (!F.Build(*this)) return false;
	const int32 RegisteredBefore = FAccess::RegisteredNodeCount(F.Manager);

	FAccess::Describe(F.Manager, F.Graph.Get());

	// A precondition, not a claim under test: every check after it would also pass if nothing had been described.
	if (!TestTrue(TEXT("the catalog knows Gated once its questline is described"), F.QuestState->IsKnownQuestTag(TAG_StepGate_Gated)))
	{
		return false;
	}
	TestEqual(TEXT("nodes the manager registered while describing"), FAccess::RegisteredNodeCount(F.Manager) - RegisteredBefore, 0);
	for (const UQuestStep* Step : { F.Gated, F.Source })
	{
		TestFalse(TEXT("a described Step has its tag written onto it"), Step->GetContextualTag().IsValid());
	}
	return true;
}

/**
 * Describing a questline that is registered and running leaves it running, whether another game describes it or its own does. In PIE a
 * client describes the very objects the server's game is running.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCatalog_DescribingLeavesARunningQuestlineAlone,
	"SimpleQuest.Catalog.DescribingARunningQuestlineLeavesItRunning", QuestStepGateTest::Flags)
bool FQuestCatalog_DescribingLeavesARunningQuestlineAlone::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	if (!F.StartLive(*this, F.Gated)) return false;
	const UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
	if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;
	const TArray<FGameplayTag> Tags = { TAG_StepGate_Questline, TAG_StepGate_Gated, TAG_StepGate_Source };
	const FString ManagerBefore = FString::Join(FAccess::DescribeManager(F.Manager), TEXT("; "));
	const FString CatalogBefore = FString::Join(ReadCatalog(F.QuestState, Tags), TEXT("; "));
	const int32 RegisteredBefore = FAccess::RegisteredNodeCount(F.Manager);

	FSecondGame Second;
	if (!Second.Build(*this)) return false;
	FAccess::Describe(Second.Manager, F.Graph.Get());   // another game, as a PIE client does
	FAccess::Describe(F.Manager, F.Graph.Get());        // the game that is running it
	FAccess::Describe(F.Manager, F.Graph.Get());        // and once more

	// A precondition, as above.
	if (!TestTrue(TEXT("the second game's catalog knows Gated once it has described the questline"),
		Second.QuestState->IsKnownQuestTag(TAG_StepGate_Gated)))
	{
		return false;
	}
	TestEqual(TEXT("the tag on Gated, which the first game is running"), F.Gated->GetContextualTag().ToString(), TAG_StepGate_Gated.ToString());
	TestTrue(TEXT("Gated still holds the objective it was running"), F.ObjectiveOf(F.Gated) == Objective);
	TestTrue(TEXT("Gated is still running in the first game"), F.IsLive(TAG_StepGate_Gated));
	TestEqual(TEXT("nodes the first game's manager has registered"), FAccess::RegisteredNodeCount(F.Manager), RegisteredBefore);
	TestEqual(TEXT("what the first game's manager keeps"), FString::Join(FAccess::DescribeManager(F.Manager), TEXT("; ")), ManagerBefore);
	TestEqual(TEXT("what the first game's catalog says"), FString::Join(ReadCatalog(F.QuestState, Tags), TEXT("; ")), CatalogBefore);

	if (!F.CompleteObjective(*this, F.Gated)) return false;
	TestTrue(TEXT("Gated completes in the first game when its objective finishes"), F.IsCompleted(TAG_StepGate_Gated));
	TestFalse(TEXT("Gated's completion reached the second game's facts"), FQuestLifecycleQuery::IsCompleted(Second.WorldState, TAG_StepGate_Gated));
	return true;
}

/**
 * A root questline is a compiled one that no other questline places. The manager reads that from what each saved questline says about
 * itself in the asset registry, so this test reads the project's own questlines: only a saved asset says anything there.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCatalog_ARootIsPlacedByNoOther,
	"SimpleQuest.Catalog.ARootQuestlineIsOneThatNoOtherPlaces", QuestStepGateTest::Flags)
bool FQuestCatalog_ARootIsPlacedByNoOther::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;

	FARFilter Filter;
	Filter.ClassPaths.Add(UQuestlineGraph::StaticClass()->GetClassPathName());
	Filter.bRecursiveClasses = true;
	TArray<FAssetData> Questlines;
	FAssetRegistryModule::GetRegistry().GetAssets(Filter, Questlines);

	// Every questline some questline places. A pair that names a tag which is no longer registered is left out, as the manager leaves it out.
	const auto IsRegistered = [](const FString& TagName) { return UGameplayTagsManager::Get().RequestGameplayTag(FName(*TagName), false).IsValid(); };
	TSet<FString> PlacedBySomething;
	for (const FAssetData& Questline : Questlines)
	{
		FString Placements;
		if (!Questline.GetTagValue(TEXT("CompiledPlacementIdentities"), Placements)) continue;
		TArray<FString> Pairs;
		Placements.ParseIntoArray(Pairs, TEXT("|"), true);
		for (const FString& Pair : Pairs)
		{
			FString PlacedAs, Identity;
			if (Pair.Split(TEXT("="), &PlacedAs, &Identity) && IsRegistered(PlacedAs) && IsRegistered(Identity)) { PlacedBySomething.Add(Identity); }
		}
	}
	TArray<FString> Expected;
	int32 Compiled = 0;
	for (const FAssetData& Questline : Questlines)
	{
		FString Identity;
		if (!Questline.GetTagValue(TEXT("CompiledIdentityTag"), Identity) || Identity.IsEmpty()) continue;
		++Compiled;
		if (!PlacedBySomething.Contains(Identity)) { Expected.Add(Questline.GetSoftObjectPath().ToString()); }
	}
	// Without a placed questline and an unplaced one there is nothing to tell apart. The plugin's QuickStart chapters have both.
	if (Expected.IsEmpty() || Expected.Num() == Compiled)
	{
		AddWarning(FString::Printf(TEXT("Nothing to check: of %d compiled questline(s) in this project, %d are placed by another. ")
			TEXT("This test needs at least one that is and one that isn't."), Compiled, Compiled - Expected.Num()));
		return true;
	}

	TArray<FString> Roots;
	for (const FAssetData& Root : FQuestStepGateTestAccess::RootQuestlineAssets(F.Manager)) { Roots.Add(Root.GetSoftObjectPath().ToString()); }
	Roots.Sort();
	Expected.Sort();
	TestEqual(TEXT("the root questlines"), FString::Join(Roots, TEXT(", ")), FString::Join(Expected, TEXT(", ")));
	return true;
}

/**
 * A Quest Giver Component's lists say what it can give now. Loading a save or starting a new game changes that without an event for each
 * quest, so a Giver that registered beforehand is brought in line in two steps. When the state is replaced, it drops what the new state
 * doesn't offer. When a questline of the save is back, it lists the quests that save has waiting for a Giver, which is when they can be
 * given and their prerequisites are known. The Giver that registers after the load is the control.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_GiverAcrossALoad,
	"SimpleQuest.StepGate.AGiverListsWhatTheLoadedGameOffers", QuestStepGateTest::Flags)
bool FQuestStepGate_GiverAcrossALoad::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;
	using FLibrary = USimpleQuestBlueprintLibrary;
	using EReason = EGiveAvailabilityChangeReason;
	const auto NameOfReason = [](const EReason Reason) { return UEnum::GetValueAsString(Reason); };

	// A Giver that registers before its questline does asks about a quest nobody has described yet.
	AddExpectedMessagePlain(TEXT("is not a known quest tag"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	enum class ESaved { OnOffer, DoorShut, Blocked, BothOnOffer };
	const auto Build = [this](FFixture& F, const ESaved Kind = ESaved::OnOffer)
	{
		if (!F.Build(*this)) return false;
		FAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Source);
		if (Kind == ESaved::BothOnOffer) { FAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated); }
		if (Kind == ESaved::DoorShut) { FAccess::Prerequisites(F.Source).AddFactLeaf(TAG_StepGate_DoorOpen); }
		return true;
	};

	// The saves that the new games below load. In each one the questline has started and Source waits for a Giver.
	const auto SaveAGame = [this, &Build](const ESaved Kind, FSimpleQuestSaveSnapshot& OutSave)
	{
		FFixture F;
		if (!Build(F, Kind)) return false;
		const auto HasAGiver = [&F](const FGameplayTag Tag)
		{
			F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(Tag));
		};
		HasAGiver(TAG_StepGate_Source);
		if (Kind == ESaved::BothOnOffer) { HasAGiver(TAG_StepGate_Gated); }
		FAccess::StartQuestline(F.Manager, F.Graph.Get());
		if (Kind == ESaved::Blocked) { F.Block(TAG_StepGate_Source); }

		const bool bCanBeGiven = Kind == ESaved::OnOffer || Kind == ESaved::BothOnOffer;
		if (!TestTrue(TEXT("the game that is saved: Source is on offer"), F.IsPendingGiver(TAG_StepGate_Source))
			|| !TestEqual(TEXT("the game that is saved: Source can be given"), F.IsEnabled(TAG_StepGate_Source), bCanBeGiven))
		{
			return false;
		}
		OutSave = FLibrary::CaptureQuestState(F.World.GetTestWorld());
		return true;
	};
	FSimpleQuestSaveSnapshot OnOffer, DoorShut, Blocked, BothOnOffer;
	if (!SaveAGame(ESaved::OnOffer, OnOffer) || !SaveAGame(ESaved::DoorShut, DoorShut) || !SaveAGame(ESaved::Blocked, Blocked)
		|| !SaveAGame(ESaved::BothOnOffer, BothOnOffer))
	{
		return false;
	}

	// What a Giver says of one quest, in words, so a failure reads as the two lists.
	const auto Says = [](const UQuestGiverComponent* Giver, const FGameplayTag Tag)
	{
		return FString::Printf(TEXT("%s, %s"), Giver->GetActivatedQuests().HasTagExact(Tag) ? TEXT("on offer") : TEXT("not on offer"),
			Giver->IsQuestEnabled(Tag) ? TEXT("can be given") : TEXT("can't be given"));
	};
	const FString Ready(TEXT("on offer, can be given"));
	const FString NotReady(TEXT("on offer, can't be given"));
	const FString Nothing(TEXT("not on offer, can't be given"));

	for (const bool bRegisteredFirst : { false, true })
	{
		const TCHAR* When = bRegisteredFirst ? TEXT("before") : TEXT("after");
		const FString Case = FString::Printf(TEXT("a new game, the Giver registered %s the load: "), When);
		FFixture F;
		if (!Build(F)) return false;
		UQuestGiverComponent* Giver = bRegisteredFirst ? F.PlaceGiver({ TAG_StepGate_Source }) : nullptr;
		FSimpleQuestSaveSnapshot Save = OnOffer;
		F.NameItsQuestline(Save);
		FLibrary::RestoreQuestState(F.World.GetTestWorld(), Save);
		if (!Giver) { Giver = F.PlaceGiver({ TAG_StepGate_Source }); }

		TestEqual(*(Case + TEXT("what the Giver says of Source")), Says(Giver, TAG_StepGate_Source), Ready);
		TestEqual(*(Case + TEXT("times its owner was told Source is available")), F.Listener->Count(TEXT("Source Available")), 1);
		if (F.Listener->AvailabilityReasons.Num() == 1)
		{
			TestEqual(*(Case + TEXT("the reason its owner was given")), NameOfReason(F.Listener->AvailabilityReasons[0]),
				NameOfReason(bRegisteredFirst ? EReason::StateReplaced : EReason::InitialCatchUp));
		}
		Giver->GiveAllQuests();
		TestTrue(*(Case + TEXT("Give All Quests started Source")), F.IsLive(TAG_StepGate_Source) && F.ObjectiveOf(F.Source) != nullptr);
		TestEqual(*(Case + TEXT("times its owner was told Source was given")), F.Listener->Count(TEXT("Source Given")), 1);
	}
	{
		// The two steps apart. A quest the save has on offer is listed when its questline is back, and not before.
		const FString Case = TEXT("a save applied, its questlines brought back later: ");
		FFixture F;
		if (!Build(F)) return false;
		UQuestGiverComponent* Giver = F.PlaceGiver({ TAG_StepGate_Source });
		FSimpleQuestSaveSnapshot Save = OnOffer;
		F.NameItsQuestline(Save);

		FLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save);
		if (!TestTrue(*(Case + TEXT("once applied, the facts have Source on offer")), F.IsPendingGiver(TAG_StepGate_Source))) return false;
		TestEqual(*(Case + TEXT("what the Giver says of Source before the questline is back")), Says(Giver, TAG_StepGate_Source), Nothing);
		TestEqual(*(Case + TEXT("times its owner was told anything before the questline is back")), F.Listener->AvailabilityReasons.Num(), 0);

		FLibrary::RestoreQuestGraphs(F.World.GetTestWorld());
		TestEqual(*(Case + TEXT("what the Giver says of Source once the questline is back")), Says(Giver, TAG_StepGate_Source), Ready);
		TestEqual(*(Case + TEXT("times its owner was told Source is available")), F.Listener->Count(TEXT("Source Available")), 1);
	}
	{
		const FString Case = TEXT("a save with Source's prerequisite unmet: ");
		FFixture F;
		if (!Build(F, ESaved::DoorShut)) return false;
		UQuestGiverComponent* Giver = F.PlaceGiver({ TAG_StepGate_Source });
		FSimpleQuestSaveSnapshot Save = DoorShut;
		F.NameItsQuestline(Save);
		FLibrary::RestoreQuestState(F.World.GetTestWorld(), Save);

		TestEqual(*(Case + TEXT("what the Giver says of Source once loaded")), Says(Giver, TAG_StepGate_Source), NotReady);
		TestEqual(*(Case + TEXT("times its owner was told Source is available, once loaded")), F.Listener->Count(TEXT("Source Available")), 0);

		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestEqual(*(Case + TEXT("what the Giver says of Source once it is met")), Says(Giver, TAG_StepGate_Source), Ready);
		TestEqual(*(Case + TEXT("times its owner was told Source is available, once it is met")), F.Listener->Count(TEXT("Source Available")), 1);
	}
	{
		const FString Case = TEXT("a save with Source Blocked: ");
		FFixture F;
		if (!Build(F)) return false;
		UQuestGiverComponent* Giver = F.PlaceGiver({ TAG_StepGate_Source });
		FSimpleQuestSaveSnapshot Save = Blocked;
		F.NameItsQuestline(Save);
		FLibrary::RestoreQuestState(F.World.GetTestWorld(), Save);

		TestEqual(*(Case + TEXT("what the Giver says of Source once loaded")), Says(Giver, TAG_StepGate_Source), NotReady);
		F.ClearBlock(TAG_StepGate_Source);
		TestEqual(*(Case + TEXT("what the Giver says of Source once the block is cleared")), Says(Giver, TAG_StepGate_Source), Ready);
	}
	{
		// Each questline says which of its quests are back. A Giver reads those again, and leaves alone a quest whose questline isn't.
		const FString Case = TEXT("told that only Source is back: ");
		FFixture F;
		if (!Build(F, ESaved::BothOnOffer)) return false;
		UQuestGiverComponent* Giver = F.PlaceGiver({ TAG_StepGate_Source, TAG_StepGate_Gated });
		FSimpleQuestSaveSnapshot Save = BothOnOffer;
		F.NameItsQuestline(Save);
		FLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save);
		if (!TestTrue(*(Case + TEXT("once applied, the facts have both on offer")),
			F.IsPendingGiver(TAG_StepGate_Source) && F.IsPendingGiver(TAG_StepGate_Gated))) return false;

		F.QuestState->OnOffersRestored.Broadcast({ TAG_StepGate_Source });
		TestEqual(*(Case + TEXT("what the Giver says of Source")), Says(Giver, TAG_StepGate_Source), Ready);
		TestEqual(*(Case + TEXT("what the Giver says of Gated")), Says(Giver, TAG_StepGate_Gated), Nothing);

		FLibrary::RestoreQuestGraphs(F.World.GetTestWorld());
		TestEqual(*(Case + TEXT("what the Giver says of Gated once the questline is back")), Says(Giver, TAG_StepGate_Gated), Ready);
	}
	{
		// A game that takes an offer the moment it hears of one. It hears when the quest is ready to be given, so the give starts it.
		const FString Case = TEXT("a game that gives Source the moment it is told of it: ");
		FFixture F;
		if (!Build(F)) return false;
		UQuestGiverComponent* Giver = F.PlaceGiver({ TAG_StepGate_Source });
		F.Listener->Answers.Add(TEXT("Source Available"), [Giver]() { Giver->GiveQuest(TAG_StepGate_Source); });
		FSimpleQuestSaveSnapshot Save = OnOffer;
		F.NameItsQuestline(Save);
		FLibrary::RestoreQuestState(F.World.GetTestWorld(), Save);

		TestTrue(*(Case + TEXT("Source runs, with its objective")), F.IsLive(TAG_StepGate_Source) && F.ObjectiveOf(F.Source) != nullptr);
		TestEqual(*(Case + TEXT("times its owner was told Source was given")), F.Listener->Count(TEXT("Source Given")), 1);
		TestEqual(*(Case + TEXT("what the Giver says of Source afterward")), Says(Giver, TAG_StepGate_Source), Nothing);
	}
	{
		// A save taken partway through the questline's start, so it holds work that was still to come. Loading it does that work first, and
		// only then says that the saved offer is back, so a game that answers by giving the quest finds nothing left over from the save.
		const FString Case = TEXT("a save with work still to come: ");
		const auto Heard = [](const FFixture& F)
		{
			return FString::Join(F.Listener->Sequence.FilterByPredicate([](const FString& Each)
			{
				return Each.EndsWith(TEXT(" Available")) || Each.EndsWith(TEXT(" Given"));
			}), TEXT(", "));
		};

		FSimpleQuestSaveSnapshot Save;
		bool bSaved = false;
		{
			FFixture F;
			if (!Build(F, ESaved::BothOnOffer)) return false;
			F.PlaceGiver({ TAG_StepGate_Source, TAG_StepGate_Gated });
			F.Listener->WhateverHappens = [&](const FString& What)
			{
				if (bSaved || What != TEXT("Source Available")) return;
				bSaved = true;
				Save = FLibrary::CaptureQuestState(F.World.GetTestWorld());
			};
			FAccess::StartQuestline(F.Manager, F.Graph.Get());
			if (!TestEqual(*(Case + TEXT("what the Giver's owner heard in the game that is saved")), Heard(F),
				FString(TEXT("Source Available, Gated Available")))
				|| !TestTrue(*(Case + TEXT("the save was taken with something still to come")), bSaved && !Save.ToDo.Items.IsEmpty()))
			{
				return false;
			}
		}

		FFixture F;
		if (!Build(F, ESaved::BothOnOffer)) return false;
		UQuestGiverComponent* Giver = F.PlaceGiver({ TAG_StepGate_Source, TAG_StepGate_Gated });
		F.Listener->Answers.Add(TEXT("Source Available"), [Giver]() { Giver->GiveQuest(TAG_StepGate_Source); });
		F.NameItsQuestline(Save);
		FLibrary::RestoreQuestState(F.World.GetTestWorld(), Save);
		TestEqual(*(Case + TEXT("what the Giver's owner heard, in order")), Heard(F),
			FString(TEXT("Gated Available, Source Available, Source Given")));
		TestTrue(*(Case + TEXT("Source runs and Gated is on offer")), F.IsLive(TAG_StepGate_Source) && F.IsPendingGiver(TAG_StepGate_Gated));
	}
	{
		// The component is still there, as one is when its level streams out, so only its own unbinding keeps it from hearing.
		const FString Case = TEXT("a Giver that ended play before the load: ");
		FFixture F;
		if (!Build(F)) return false;
		UQuestGiverComponent* Giver = F.PlaceGiver({ TAG_StepGate_Source });
		static_cast<UActorComponent*>(Giver)->EndPlay(EEndPlayReason::RemovedFromWorld);   // public on the base class
		if (!TestFalse(*(Case + TEXT("the Giver is still in play")), Giver->HasBegunPlay())) return false;
		FSimpleQuestSaveSnapshot Save = OnOffer;
		F.NameItsQuestline(Save);
		FLibrary::RestoreQuestState(F.World.GetTestWorld(), Save);
		TestEqual(*(Case + TEXT("times its owner was told anything")), F.Listener->AvailabilityReasons.Num(), 0);
	}
	{
		// The same game, gone back to an earlier save in which Source was still on offer.
		const FString Case = TEXT("the same game, back to a save with Source on offer: ");
		FFixture F;
		if (!Build(F)) return false;
		UQuestGiverComponent* Giver = F.PlaceGiver({ TAG_StepGate_Source });
		FAccess::StartQuestline(F.Manager, F.Graph.Get());
		if (!TestEqual(*(Case + TEXT("what the Giver says of Source before the save")), Says(Giver, TAG_StepGate_Source), Ready)) return false;
		const FSimpleQuestSaveSnapshot Save = FLibrary::CaptureQuestState(F.World.GetTestWorld());
		Giver->GiveAllQuests();
		if (!TestTrue(*(Case + TEXT("after the give, Source runs and the Giver has nothing to give")),
			F.IsLive(TAG_StepGate_Source) && !Giver->CanGiveAnyQuests())) return false;

		FLibrary::RestoreQuestState(F.World.GetTestWorld(), Save);
		TestEqual(*(Case + TEXT("what the Giver says of Source once loaded")), Says(Giver, TAG_StepGate_Source), Ready);
		TestEqual(*(Case + TEXT("times its owner was told Source is available, before the save and after the load")),
			F.Listener->Count(TEXT("Source Available")), 2);
		if (F.Listener->AvailabilityReasons.Num() > 0)
		{
			TestEqual(*(Case + TEXT("the last reason its owner was given")), NameOfReason(F.Listener->AvailabilityReasons.Last()),
				NameOfReason(EReason::StateReplaced));
		}
	}
	{
		// The same game, gone back to a save from before the questline started.
		const FString Case = TEXT("the same game, back to a save from before the offer: ");
		FFixture F;
		if (!Build(F)) return false;
		UQuestGiverComponent* Giver = F.PlaceGiver({ TAG_StepGate_Source });
		const FSimpleQuestSaveSnapshot Save = FLibrary::CaptureQuestState(F.World.GetTestWorld());
		FAccess::StartQuestline(F.Manager, F.Graph.Get());
		if (!TestEqual(*(Case + TEXT("what the Giver says of Source before the load")), Says(Giver, TAG_StepGate_Source), Ready)) return false;

		FLibrary::RestoreQuestState(F.World.GetTestWorld(), Save);
		if (!TestFalse(*(Case + TEXT("once loaded, the facts have Source on offer")), F.IsPendingGiver(TAG_StepGate_Source))) return false;
		TestEqual(*(Case + TEXT("what the Giver says of Source once loaded")), Says(Giver, TAG_StepGate_Source), Nothing);
		TestFalse(*(Case + TEXT("Can Give Any Quests")), Giver->CanGiveAnyQuests());
		TestEqual(*(Case + TEXT("times its owner was told Source is unavailable")), F.Listener->Count(TEXT("Source Unavailable")), 1);
		if (F.Listener->AvailabilityReasons.Num() > 0)
		{
			TestEqual(*(Case + TEXT("the last reason its owner was given")), NameOfReason(F.Listener->AvailabilityReasons.Last()),
				NameOfReason(EReason::StateReplaced));
		}
	}
	{
		const FString Case = TEXT("a new game started with Reset Quest State: ");
		FFixture F;
		if (!Build(F)) return false;
		UQuestGiverComponent* Giver = F.PlaceGiver({ TAG_StepGate_Source });
		FAccess::StartQuestline(F.Manager, F.Graph.Get());
		if (!TestEqual(*(Case + TEXT("what the Giver says of Source beforehand")), Says(Giver, TAG_StepGate_Source), Ready)) return false;

		FLibrary::ResetQuestState(F.World.GetTestWorld());
		TestEqual(*(Case + TEXT("what the Giver says of Source afterward")), Says(Giver, TAG_StepGate_Source), Nothing);
		TestFalse(*(Case + TEXT("Can Give Any Quests")), Giver->CanGiveAnyQuests());
		TestEqual(*(Case + TEXT("times its owner was told Source is unavailable")), F.Listener->Count(TEXT("Source Unavailable")), 1);
	}
	return true;
}

/**
 * Two games in one process can run the same questline asset, as a server and a client do in one editor play session, and they share
 * its compiled nodes. A node is told which game it is working for each time the manager activates it, so it checks that game's
 * facts. It used to check the facts of whichever game loaded the questline last.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_ActivationChecksItsOwnGame,
	"SimpleQuest.NodeCall.AnActivatedNodeChecksTheFactsOfTheGameThatActivatedIt", QuestStepGateTest::Flags)
bool FQuestNodeCall_ActivationChecksItsOwnGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const bool bOpenInFirst : { true, false })
	{
		const FString Case = bOpenInFirst ? TEXT("the door is open in the first game only: ") : TEXT("the door is open in the second game only: ");
		FChapterFixture First;
		FFixture Second;
		if (!First.Build(*this) || !Second.Build(*this)) return false;
		FQuestStepGateTestAccess::AddEntry(First.Chapter, TAG_StepGate_Inner);
		FQuestStepGateTestAccess::Prerequisites(First.Chapter).AddFactLeaf(TAG_StepGate_DoorOpen);
		Second.Graph = First.Graph;
		(bOpenInFirst ? First.WorldState : Second.WorldState)->AddFact(TAG_StepGate_DoorOpen);

		// The second game loads the questline after the first, so it is the game each node last registered with.
		First.Register();
		Second.Register();

		First.RequestActivation(TAG_StepGate_Chapter);
		TestEqual(*(Case + TEXT("Chapter, activated by the first game, is waiting on its prerequisite")),
			First.IsWaiting(First.Chapter), !bOpenInFirst);
	}
	return true;
}

/**
 * A utility node does its work in the game that activated it. That game's quest manager carries the work out, and the node asks the
 * call for that game's facts. Both used to be the game that loaded the questline last.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_UtilityWorkIsDoneInItsOwnGame,
	"SimpleQuest.NodeCall.AUtilityNodeDoesItsWorkInTheGameThatActivatedIt", QuestStepGateTest::Flags)
bool FQuestNodeCall_UtilityWorkIsDoneInItsOwnGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	UQuestStepGateTestAddFact* Adder = nullptr;
	FQuestStepGateTestAccess::AddEntry(First.Graph.Get(), First.AddUtility(TAG_StepGate_Questline, Adder));
	FQuestStepGateTestAccess::AddFact(Adder, TAG_StepGate_DoorOpen);
	Second.Graph = First.Graph;

	// The second game loads the questline after the first, so it is the game each node last registered with.
	First.Register();
	Second.Register();

	FQuestStepGateTestAccess::StartQuestline(First.Manager, First.Graph.Get());
	TestTrue(TEXT("the first game, which started the questline, has the fact its Add Fact node adds"), First.WorldState->HasFact(TAG_StepGate_DoorOpen));
	TestFalse(TEXT("the second game has that fact"), Second.WorldState->HasFact(TAG_StepGate_DoorOpen));
	return true;
}

/**
 * A Quest that waited on its prerequisites and then started is no longer woken by them, in any game. The quest manager of the game that
 * activated it was listening on its behalf, and stops when the Quest starts.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AStartedQuestStopsWaiting,
	"SimpleQuest.NodeCall.AQuestThatStartedNoLongerWakesOnItsPrerequisites", QuestStepGateTest::Flags)
bool FQuestNodeCall_AStartedQuestStopsWaiting::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FChapterFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	FQuestStepGateTestAccess::AddEntry(First.Chapter, TAG_StepGate_Inner);
	FQuestStepGateTestAccess::Prerequisites(First.Chapter).AddFactLeaf(TAG_StepGate_DoorOpen);
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	// It waits, is Blocked, has its prerequisite met while Blocked, and starts when the block is cleared: the first game's manager asks it
	// to look again.
	First.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Chapter is waiting on its prerequisite"), First.IsWaiting(First.Chapter))) return false;
	First.Block(TAG_StepGate_Chapter);
	First.WorldState->AddFact(TAG_StepGate_DoorOpen);
	First.ClearBlock(TAG_StepGate_Chapter);
	if (!TestFalse(TEXT("Chapter is still waiting once the block is cleared"), First.IsWaiting(First.Chapter))) return false;

	// A subscription left behind hears this, and starts Chapter a second time.
	const int32 StartsInFirst = First.StartsOf(TAG_StepGate_Chapter);
	const int32 StartsInSecond = Second.StartsOf(TAG_StepGate_Chapter);
	Second.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("times Chapter has started in the first game, after the second game's door opened"), First.StartsOf(TAG_StepGate_Chapter), StartsInFirst);
	TestEqual(TEXT("times Chapter has started in the second game, after its door opened"), Second.StartsOf(TAG_StepGate_Chapter), StartsInSecond);
	return true;
}

/**
 * A Step starts in the game that activated it. The Step tells the quest manager of the game in its call that it has started, and that
 * manager writes the Step's state and starts its objective. The report used to go to the game that loaded the questline last.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AStepStartsInItsOwnGame,
	"SimpleQuest.NodeCall.AStepStartsInTheGameThatActivatedIt", QuestStepGateTest::Flags)
bool FQuestNodeCall_AStepStartsInItsOwnGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	Second.Graph = First.Graph;

	// The second game loads the questline after the first, so it is the game each node last registered with.
	First.Register();
	Second.Register();

	First.RequestActivation(TAG_StepGate_Source);
	TestTrue(TEXT("Source is Live in the first game, which activated it"), First.IsLive(TAG_StepGate_Source));
	TestFalse(TEXT("Source is Live in the second game"), Second.IsLive(TAG_StepGate_Source));
	TestEqual(TEXT("times Source has started in the first game"), First.StartsOf(TAG_StepGate_Source), 1);
	TestEqual(TEXT("times Source has started in the second game"), Second.StartsOf(TAG_StepGate_Source), 0);
	return true;
}

/**
 * An activation a prerequisite refuses is recorded in the game that asked for it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_ARefusalIsRecordedInItsOwnGame,
	"SimpleQuest.NodeCall.ARefusedActivationIsRecordedInTheGameThatAskedForIt", QuestStepGateTest::Flags)
bool FQuestNodeCall_ARefusalIsRecordedInItsOwnGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FChapterFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	FQuestStepGateTestAccess::AddEntry(First.Chapter, TAG_StepGate_Inner);
	FQuestStepGateTestAccess::Prerequisites(First.Chapter).AddFactLeaf(TAG_StepGate_DoorOpen);
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	First.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Chapter is waiting on its prerequisite"), First.IsWaiting(First.Chapter))) return false;
	TestEqual(TEXT("refused activations of Chapter on record in the first game, which asked"),
		First.QuestState->GetRefusalHistory(TAG_StepGate_Chapter).Num(), 1);
	TestEqual(TEXT("refused activations of Chapter on record in the second game"),
		Second.QuestState->GetRefusalHistory(TAG_StepGate_Chapter).Num(), 0);
	return true;
}

/**
 * What a utility node leads to is activated in the game that reached the utility node. The node tells the quest manager of the game in
 * its call that its work is done, and that manager activates what comes next.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AUtilityNodeLeadsOnInItsOwnGame,
	"SimpleQuest.NodeCall.WhatAUtilityNodeLeadsToStartsInTheGameThatReachedIt", QuestStepGateTest::Flags)
bool FQuestNodeCall_AUtilityNodeLeadsOnInItsOwnGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	UQuestStepGateTestAddFact* Adder = nullptr;
	FQuestStepGateTestAccess::AddEntry(First.Graph.Get(), First.AddUtility(TAG_StepGate_Questline, Adder));
	FQuestStepGateTestAccess::AddFact(Adder, TAG_StepGate_DoorOpen);
	FQuestStepGateTestAccess::WireForward(Adder, TAG_StepGate_Source);
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	FQuestStepGateTestAccess::StartQuestline(First.Manager, First.Graph.Get());
	TestTrue(TEXT("Source, which the Add Fact node leads to, is Live in the first game"), First.IsLive(TAG_StepGate_Source));
	TestFalse(TEXT("Source is Live in the second game"), Second.IsLive(TAG_StepGate_Source));
	return true;
}

/**
 * A Step's objective is registered with the game that started the Step, and taken off that game's list when the Step ends there. The
 * Step is handed the call for both, and asks it which game.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AnObjectiveIsRegisteredWithItsOwnGame,
	"SimpleQuest.NodeCall.AStepsObjectiveIsRegisteredWithTheGameThatStartedIt", QuestStepGateTest::Flags)
bool FQuestNodeCall_AnObjectiveIsRegisteredWithItsOwnGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();
	First.RequestActivation(TAG_StepGate_Source);
	if (!TestTrue(TEXT("Source is Live in the first game, which activated it"), First.IsLive(TAG_StepGate_Source))) return false;

	TestNotNull(TEXT("the objective the first game lists for Source"), First.QuestState->GetActiveObjectiveForTag(TAG_StepGate_Source));
	TestNull(TEXT("the objective the second game lists for Source"), Second.QuestState->GetActiveObjectiveForTag(TAG_StepGate_Source));

	First.Resolve(TAG_StepGate_Source, TAG_StepGate_Done);
	if (!TestTrue(TEXT("Source completed in the first game, which resolved it"), First.IsCompleted(TAG_StepGate_Source))) return false;
	TestNull(TEXT("the objective the first game lists for Source once Source is resolved"),
		First.QuestState->GetActiveObjectiveForTag(TAG_StepGate_Source));
	return true;
}

/**
 * A Quest that waits on its prerequisite starts in the game that activated it, when that game meets the prerequisite. That game's quest
 * manager listens on its own bus on the Quest's behalf, and has the Quest look again in that game. The Quest used to listen itself, on the
 * bus of the game that loaded the questline last, and started there.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AWaitingQuestStartsInItsOwnGame,
	"SimpleQuest.NodeCall.AWaitingQuestStartsWhenTheGameThatActivatedItMeetsItsPrerequisite", QuestStepGateTest::Flags)
bool FQuestNodeCall_AWaitingQuestStartsInItsOwnGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FChapterFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	FQuestStepGateTestAccess::AddEntry(First.Chapter, TAG_StepGate_Inner);
	FQuestStepGateTestAccess::Prerequisites(First.Chapter).AddFactLeaf(TAG_StepGate_DoorOpen);
	Second.Graph = First.Graph;

	// The second game loads the questline after the first, so it is the game each node last registered with.
	First.Register();
	Second.Register();

	First.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("the first game, which activated Chapter, is waiting on its prerequisite"), First.IsWaiting(First.Chapter))) return false;
	TestFalse(TEXT("the second game, which never activated Chapter, is waiting on its prerequisite"), Second.IsWaiting(First.Chapter));

	Second.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("times Chapter has started in the second game, once the second game's door opened"), Second.StartsOf(TAG_StepGate_Chapter), 0);
	TestEqual(TEXT("times Chapter has started in the first game, whose door is still shut"), First.StartsOf(TAG_StepGate_Chapter), 0);
	if (!TestTrue(TEXT("the first game is still waiting on Chapter's prerequisite"), First.IsWaiting(First.Chapter))) return false;

	First.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("times Chapter has started in the first game, once its own door opened"), First.StartsOf(TAG_StepGate_Chapter), 1);
	TestTrue(TEXT("Inner, which Chapter starts, is Live in the first game"), First.IsLive(TAG_StepGate_Inner));
	TestEqual(TEXT("times Chapter has started in the second game after that"), Second.StartsOf(TAG_StepGate_Chapter), 0);
	TestFalse(TEXT("the first game is waiting on Chapter's prerequisite once Chapter has started"), First.IsWaiting(First.Chapter));
	return true;
}

/**
 * A Prerequisite Rule keeps its fact in each game by that game's own facts. Each game's quest manager listens for what the rule checks,
 * on its own bus, and has the rule check again in that game. The rule used to listen itself, and checked the game that loaded the
 * questline last, whichever game the change was in.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_ARuleFollowsItsOwnGame,
	"SimpleQuest.NodeCall.APrerequisiteRuleKeepsItsFactInEachGameByThatGamesFacts", QuestStepGateTest::Flags)
bool FQuestNodeCall_ARuleFollowsItsOwnGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	const FSaveTags MoreTags;   // FactA, which the rule keeps
	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	UQuestPrereqRuleNode* Rule = nullptr;
	First.AddUtility(TAG_StepGate_Questline, Rule);
	FQuestStepGateTestAccess::MakeRule(Rule, TAG_StepGate_FactA).AddFactLeaf(TAG_StepGate_DoorOpen);
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	First.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestTrue(TEXT("the first game has the rule's fact once its door is open"), First.WorldState->HasFact(TAG_StepGate_FactA));
	TestFalse(TEXT("the second game, whose door is shut, has the rule's fact"), Second.WorldState->HasFact(TAG_StepGate_FactA));

	Second.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestTrue(TEXT("the second game has the rule's fact once its own door is open"), Second.WorldState->HasFact(TAG_StepGate_FactA));

	First.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	TestFalse(TEXT("the first game has the rule's fact once its door is shut again"), First.WorldState->HasFact(TAG_StepGate_FactA));
	TestTrue(TEXT("the second game, whose door is still open, has the rule's fact"), Second.WorldState->HasFact(TAG_StepGate_FactA));
	return true;
}

/**
 * An Activation Group opens in the game that triggered it. Each game's quest manager listens for the group on its own bus, on behalf of
 * the group's listener, and passes the activation on in that game. The listener used to listen itself, and passed every game's activation
 * on in the game that loaded the questline last.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AGroupOpensInItsOwnGame,
	"SimpleQuest.NodeCall.AnActivationGroupOpensInTheGameThatTriggeredIt", QuestStepGateTest::Flags)
bool FQuestNodeCall_AGroupOpensInItsOwnGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	UQuestStepGateTestGroupSetter* Setter = nullptr;
	UQuestStepGateTestGroupListener* Opened = nullptr;
	FAccess::AddEntry(First.Graph.Get(), First.AddUtility(TAG_StepGate_Questline, Setter));
	First.AddUtility(TAG_StepGate_Questline, Opened);
	FAccess::SetGroup(Setter, TAG_StepGate_DoorOpen);
	FAccess::SetGroup(Opened, TAG_StepGate_DoorOpen);
	FAccess::WireForward(Opened, TAG_StepGate_Source);
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	FAccess::StartQuestline(First.Manager, First.Graph.Get());
	TestEqual(TEXT("times Source, which the group leads to, has started in the first game, which triggered the group"),
		First.StartsOf(TAG_StepGate_Source), 1);
	TestEqual(TEXT("times Source has started in the second game"), Second.StartsOf(TAG_StepGate_Source), 0);

	FAccess::StartQuestline(Second.Manager, Second.Graph.Get());
	TestEqual(TEXT("times Source has started in the second game, once it triggered the group itself"), Second.StartsOf(TAG_StepGate_Source), 1);
	TestEqual(TEXT("times Source has started in the first game after that"), First.StartsOf(TAG_StepGate_Source), 1);
	return true;
}

namespace QuestStepGateTest
{
	/** What happens in a game to meet one kind of prerequisite. */
	enum class EMetBy : uint8 { AFactAdded, SourceCompleting, SourceStarting };

	/** One kind of thing a prerequisite can read: how to write it into an expression, and what a game does to meet it. */
	struct FPrerequisiteKind
	{
		FString Name;
		TFunction<void(FFixture&, FPrerequisiteExpression&)> Write;
		TFunction<bool(FAutomationTestBase&, FFixture&)> Meet;
		EMetBy MetBy;
	};

	/** Every kind but a fact going away, which only some listeners hear. A test that uses these covers that one itself. */
	TArray<FPrerequisiteKind> EveryKindOfPrerequisite()
	{
		const auto OpenTheDoor  = [](FAutomationTestBase&, FFixture& F) { F.WorldState->AddFact(TAG_StepGate_DoorOpen); return true; };
		const auto StartSource  = [](FAutomationTestBase& Test, FFixture& F) { return F.StartLive(Test, F.Source); };
		const auto FinishSource = [](FAutomationTestBase& Test, FFixture& F)
		{
			return F.StartLive(Test, F.Source) && F.CompleteObjective(Test, F.Source);
		};
		using FReads = FPrerequisiteExpression;
		return {
			{ TEXT("a fact"),
				[](FFixture&, FReads& Reads) { Reads.AddFactLeaf(TAG_StepGate_DoorOpen); },
				OpenTheDoor, EMetBy::AFactAdded },
			{ TEXT("a quest resolved with an outcome"),
				[](FFixture&, FReads& Reads) { Reads.AddResolutionLeaf(TAG_StepGate_Source.GetTagName(), TAG_StepGate_Done); },
				FinishSource, EMetBy::SourceCompleting },
			{ TEXT("a quest resolved by a path"),
				[](FFixture&, FReads& Reads) { Reads.AddPathLeaf(TAG_StepGate_Source.GetTagName(), TAG_StepGate_Done.GetTagName()); },
				FinishSource, EMetBy::SourceCompleting },
			{ TEXT("a quest resolved by a path that a replay forgets"),
				[](FFixture& F, FReads& Reads)
				{
					FQuestStepGateTestAccess::SetResettable(F.Source, true);
					Reads.AddPathLeaf(TAG_StepGate_Source.GetTagName(), TAG_StepGate_Done.GetTagName(), true);
				},
				FinishSource, EMetBy::SourceCompleting },
			{ TEXT("an outcome any quest resolved with"),
				[](FFixture&, FReads& Reads) { Reads.AddOutcomeLeaf(TAG_StepGate_Done); },
				FinishSource, EMetBy::SourceCompleting },
			{ TEXT("a quest being entered"),
				[](FFixture&, FReads& Reads) { Reads.AddEntryLeaf(TAG_StepGate_Source.GetTagName(), FGameplayTag()); },
				StartSource, EMetBy::SourceStarting } };
	}
}

/**
 * What waits on a prerequisite starts when the prerequisite is met, whatever kind of thing the prerequisite reads. The quest manager
 * listens for each kind on behalf of each node that waits, so a Quest and a Prerequisite Gate waiting on the same thing each start once.
 * Only a Prerequisite Gate is also woken by a fact going away.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_EveryKindOfPrerequisiteWakesWhatWaits,
	"SimpleQuest.StepGate.WhatWaitsOnAPrerequisiteStartsOnceWhenItIsMetWhateverItReads", QuestStepGateTest::Flags)
bool FQuestStepGate_EveryKindOfPrerequisiteWakesWhatWaits::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	for (const FPrerequisiteKind& Kind : EveryKindOfPrerequisite())
	{
		const FString Case = Kind.Name + TEXT(": ");
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestGate* Gate = nullptr;
		const FName GateKey = F.AddUtility(TAG_StepGate_Questline, Gate);
		FAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Chapter);
		FAccess::AddEntry(F.Graph.Get(), GateKey);
		FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FAccess::WireForward(Gate, TAG_StepGate_Gated);
		Kind.Write(F, FAccess::Prerequisites(F.Chapter));
		Kind.Write(F, FAccess::Prerequisites(Gate));
		FAccess::StartQuestline(F.Manager, F.Graph.Get());
		if (!TestTrue(*(Case + TEXT("Chapter waits on it")), F.IsWaiting(F.Chapter))) return false;
		if (!TestTrue(*(Case + TEXT("the gate waits on it")), F.IsWaiting(Gate))) return false;

		if (!Kind.Meet(*this, F)) return false;
		TestEqual(*(Case + TEXT("times Chapter has started once it is met")), F.StartsOf(TAG_StepGate_Chapter), 1);
		TestTrue(*(Case + TEXT("Inner, which Chapter starts, is Live")), F.IsLive(TAG_StepGate_Inner));
		TestEqual(*(Case + TEXT("times Gated, which the gate leads to, has started")), F.StartsOf(TAG_StepGate_Gated), 1);
		TestFalse(*(Case + TEXT("Chapter still waits on it")), F.IsWaiting(F.Chapter));
		TestFalse(*(Case + TEXT("the gate still waits on it")), F.IsWaiting(Gate));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestGate* Gate = nullptr;
		FAccess::AddEntry(F.Graph.Get(), F.AddUtility(TAG_StepGate_Questline, Gate));
		FAccess::WireForward(Gate, TAG_StepGate_Gated);
		FPrerequisiteExpression& Reads = FAccess::Prerequisites(Gate);
		const int32 NotIndex = Reads.AddNot();
		Reads.AddCombinatorChild(NotIndex, Reads.AddFactLeaf(TAG_StepGate_DoorOpen));
		Reads.RootIndex = NotIndex;
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		FAccess::StartQuestline(F.Manager, F.Graph.Get());
		if (!TestTrue(TEXT("a fact going away: the gate waits while the door is open"), F.IsWaiting(Gate))) return false;

		F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
		TestEqual(TEXT("a fact going away: times Gated, which the gate leads to, has started"), F.StartsOf(TAG_StepGate_Gated), 1);
		TestFalse(TEXT("a fact going away: the gate still waits"), F.IsWaiting(Gate));
	}
	return true;
}

/**
 * A Prerequisite Rule keeps its fact for as long as what it checks is met, whatever kind of thing that reads. The quest manager listens
 * for each kind on the rule's behalf from the time the questline is registered. A rule hears a fact going away too: that is what takes
 * its own fact away again, and what meets a rule that checks for a fact being absent.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ARuleFollowsEveryKindOfPrerequisite,
	"SimpleQuest.StepGate.APrerequisiteRuleKeepsItsFactWhileWhatItChecksIsMet", QuestStepGateTest::Flags)
bool FQuestStepGate_ARuleFollowsEveryKindOfPrerequisite::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	for (const FPrerequisiteKind& Kind : EveryKindOfPrerequisite())
	{
		const FString Case = Kind.Name + TEXT(": ");
		const FSaveTags MoreTags;   // FactA, which the rule keeps
		FFixture F;
		if (!F.Build(*this)) return false;
		UQuestPrereqRuleNode* Rule = nullptr;
		F.AddUtility(TAG_StepGate_Questline, Rule);
		Kind.Write(F, FAccess::MakeRule(Rule, TAG_StepGate_FactA));
		F.Register();
		if (!TestFalse(*(Case + TEXT("the game has the rule's fact before what the rule checks is met")), F.WorldState->HasFact(TAG_StepGate_FactA)))
		{
			return false;
		}

		if (!Kind.Meet(*this, F)) return false;
		TestTrue(*(Case + TEXT("the game has the rule's fact once what the rule checks is met")), F.WorldState->HasFact(TAG_StepGate_FactA));
	}
	for (const bool bAbsent : { false, true })
	{
		const FString Case = bAbsent ? TEXT("a rule that checks a fact is absent: ") : TEXT("a rule that checks a fact: ");
		const FSaveTags MoreTags;
		FFixture F;
		if (!F.Build(*this)) return false;
		UQuestPrereqRuleNode* Rule = nullptr;
		F.AddUtility(TAG_StepGate_Questline, Rule);
		FPrerequisiteExpression& Checks = FAccess::MakeRule(Rule, TAG_StepGate_FactA);
		const int32 DoorIndex = Checks.AddFactLeaf(TAG_StepGate_DoorOpen);
		if (bAbsent)
		{
			const int32 NotIndex = Checks.AddNot();
			Checks.AddCombinatorChild(NotIndex, DoorIndex);
			Checks.RootIndex = NotIndex;
		}
		F.Register();
		TestEqual(*(Case + TEXT("the game has the rule's fact while the door is shut")), F.WorldState->HasFact(TAG_StepGate_FactA), bAbsent);
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestEqual(*(Case + TEXT("the game has the rule's fact once the door is open")), F.WorldState->HasFact(TAG_StepGate_FactA), !bAbsent);
		F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
		TestEqual(*(Case + TEXT("the game has the rule's fact once the door is shut again")), F.WorldState->HasFact(TAG_StepGate_FactA), bAbsent);
	}
	return true;
}

/**
 * A subscriber that hears a fact first can end the run of a Quest that was waiting on that fact. The bus goes on to call everything that
 * was listening when the fact was added, so the quest manager is still told, and it checks the Quest is still waiting before it has the
 * Quest look again.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_AWaitThatEndedDuringTheEventStartsNothing,
	"SimpleQuest.StepGate.AQuestWhoseRunEndedAsItsPrerequisiteWasMetDoesNotStart", QuestStepGateTest::Flags)
bool FQuestStepGate_AWaitThatEndedDuringTheEventStartsNothing::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FChapterFixture F;
	if (!F.Build(*this)) return false;
	FAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Chapter);
	FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
	FAccess::Prerequisites(F.Chapter).AddFactLeaf(TAG_StepGate_DoorOpen);

	// This subscribes before Chapter starts waiting, so it hears the door open first.
	bool bEnded = false;
	F.Signals->SubscribeMessage<FWorldStateFactAddedEvent>(TAG_StepGate_DoorOpen, F.Listener.Get(), &UQuestStepGateTestListener::OnFactAdded,
		FSignalRoutingDefaults::ExactOnly);
	F.Listener->WhateverHappens = [&F, &bEnded](const FString& What)
	{
		if (bEnded) return;
		bEnded = true;
		FAccess::EndQuestlineRun(F.Manager, F.Graph.Get());
	};
	FAccess::StartQuestline(F.Manager, F.Graph.Get());
	if (!TestTrue(TEXT("Chapter waits on its prerequisite"), F.IsWaiting(F.Chapter))) return false;

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	if (!TestTrue(TEXT("the questline's run was ended as the door opened"), bEnded)) return false;
	TestFalse(TEXT("Chapter still waits on its prerequisite after its run ended"), F.IsWaiting(F.Chapter));
	TestEqual(TEXT("times Chapter has started"), F.StartsOf(TAG_StepGate_Chapter), 0);
	TestFalse(TEXT("Chapter started"), F.IsStarted(TAG_StepGate_Chapter));
	TestFalse(TEXT("Inner, which Chapter starts, is Live"), F.IsLive(TAG_StepGate_Inner));
	return true;
}

/**
 * A Prerequisite Gate passes one event on once. A Step's completion can reach a waiting gate twice: it meets the gate's prerequisite, so
 * the quest manager, which was listening for that, wakes the gate, and then the Step's own wire activates the gate as well. The manager
 * tells the gate which event woke it, and the wire brings the same event, so the gate lets the second one go by.
 *
 * A quest being entered comes after the others, because there the event is another Step's completion: one of its wires enters Source,
 * and the next leads to the gate. ENTRY RECORDED says which event entered the quest, and the gate goes by that. A plain fact is left
 * out, because it has no event behind it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_AWokenGatePassesOneEventOnOnce,
	"SimpleQuest.StepGate.AGateWokenByAnEventPassesItOnOnceWhenAWireBringsItToo", QuestStepGateTest::Flags)
bool FQuestStepGate_AWokenGatePassesOneEventOnOnce::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	for (const FPrerequisiteKind& Kind : EveryKindOfPrerequisite())
	{
		if (Kind.MetBy != EMetBy::SourceCompleting) continue;
		const FString Case = Kind.Name + TEXT(": ");
		FFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestGate* Gate = nullptr;
		UQuestStepGateTestUtility* Counter = nullptr;
		const FName GateKey = F.AddUtility(TAG_StepGate_Questline, Gate);
		FAccess::AddEntry(F.Graph.Get(), GateKey);
		FAccess::WireForward(Gate, F.AddUtility(TAG_StepGate_Questline, Counter));
		Kind.Write(F, FAccess::Prerequisites(Gate));

		// Source's completion is the event: it meets the gate's prerequisite, and Source's own wire leads to the gate. A compiled Step
		// has an authored ID, which its events are known by.
		FAccess::SetAuthoredId(F.Source, FGuid::NewGuid());
		FAccess::WireOutcome(F.Source, TAG_StepGate_Done, GateKey);

		FAccess::StartQuestline(F.Manager, F.Graph.Get());
		if (!TestTrue(*(Case + TEXT("the gate waits on it")), F.IsWaiting(Gate))) return false;
		if (!Kind.Meet(*this, F)) return false;
		TestEqual(*(Case + TEXT("times the gate passed Source's completion on")), Counter->TimesActivated, 1);
		TestFalse(*(Case + TEXT("the gate still waits on it")), F.IsWaiting(Gate));
	}

	// A quest being entered. Gated's completion is the event: its first wire enters Source, which meets the gate's prerequisite, and
	// its second leads to the gate.
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestGate* Gate = nullptr;
		UQuestStepGateTestUtility* Counter = nullptr;
		const FName GateKey = F.AddUtility(TAG_StepGate_Questline, Gate);
		FAccess::AddEntry(F.Graph.Get(), GateKey);
		FAccess::WireForward(Gate, F.AddUtility(TAG_StepGate_Questline, Counter));
		FAccess::Prerequisites(Gate).AddEntryLeaf(TAG_StepGate_Source.GetTagName(), FGameplayTag());
		FAccess::SetAuthoredId(F.Gated, FGuid::NewGuid());
		FAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Source);
		FAccess::WireOutcome(F.Gated, TAG_StepGate_Done, GateKey);

		FAccess::StartQuestline(F.Manager, F.Graph.Get());
		if (!TestTrue(TEXT("a quest being entered: the gate waits on it"), F.IsWaiting(Gate))) return false;
		if (!F.StartLive(*this, F.Gated) || !F.CompleteObjective(*this, F.Gated)) return false;
		if (!TestTrue(TEXT("a quest being entered: Gated's completion entered Source"), F.IsLive(TAG_StepGate_Source))) return false;
		TestEqual(TEXT("a quest being entered: times the gate passed Gated's completion on"), Counter->TimesActivated, 1);
		TestFalse(TEXT("a quest being entered: the gate still waits on it"), F.IsWaiting(Gate));
	}
	return true;
}

/**
 * The quest manager holds one set of subscriptions for a node, however often it is asked to listen for it. A Quest activated again while
 * it waits has the manager listen again, and what the manager was listening to before is released, not left on the bus. The same goes
 * for a Prerequisite Rule and an Activation Group listener, if one were ever registered twice.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ListeningAgainReplacesWhatWasListenedTo,
	"SimpleQuest.StepGate.TheManagerListensOnceForANodeHoweverOftenItIsAsked", QuestStepGateTest::Flags)
bool FQuestStepGate_ListeningAgainReplacesWhatWasListenedTo::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	const FSaveTags MoreTags;   // FactA, which the rule keeps, FactB, which it checks, and Group
	FChapterFixture F;
	if (!F.Build(*this)) return false;
	UQuestPrereqRuleNode* Rule = nullptr;
	UQuestStepGateTestGroupListener* Listener = nullptr;
	F.AddUtility(TAG_StepGate_Questline, Rule);
	F.AddUtility(TAG_StepGate_Questline, Listener);
	FAccess::MakeRule(Rule, TAG_StepGate_FactA).AddFactLeaf(TAG_StepGate_FactB);
	FAccess::SetGroup(Listener, TAG_StepGate_Group);
	FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
	FAccess::Prerequisites(F.Chapter).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();

	// Each is asked for twice. A Quest activated again while it waits asks again by itself.
	F.RequestActivation(TAG_StepGate_Chapter);
	F.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Chapter waits on its prerequisite"), F.IsWaiting(F.Chapter))) return false;
	FAccess::ListenAgain(F.Manager, Rule);
	FAccess::ListenAgain(F.Manager, Listener);

	// Taking the manager off a channel says how many subscriptions it had there, so these come last.
	TestEqual(TEXT("subscriptions the manager holds for Chapter: the door opening"),
		F.Signals->UnsubscribeFromChannel(TAG_StepGate_DoorOpen, F.Manager), 1);
	TestEqual(TEXT("subscriptions the manager holds for the rule: what it checks being added, and being removed"),
		F.Signals->UnsubscribeFromChannel(TAG_StepGate_FactB, F.Manager), 2);
	TestEqual(TEXT("subscriptions the manager holds for the group listener"),
		F.Signals->UnsubscribeFromChannel(TAG_StepGate_Group, F.Manager), 1);
	return true;
}

/**
 * A node counts as waiting only while there is something to listen to on its behalf. A prerequisite whose one tag is not a registered
 * tag, as when the tag was deleted from the project, is never met and reads nothing that can change. The Quest that has it does not
 * start, and does not count as waiting either.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_NothingToListenForIsNotWaiting,
	"SimpleQuest.StepGate.AQuestWhosePrerequisiteReadsNothingThatCanChangeIsNotWaiting", QuestStepGateTest::Flags)
bool FQuestStepGate_NothingToListenForIsNotWaiting::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FChapterFixture F;
	if (!F.Build(*this)) return false;
	FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
	FAccess::Prerequisites(F.Chapter).AddFactLeaf(FGameplayTag());
	F.Register();

	F.RequestActivation(TAG_StepGate_Chapter);
	TestEqual(TEXT("times Chapter has started"), F.StartsOf(TAG_StepGate_Chapter), 0);
	TestFalse(TEXT("Chapter counts as waiting on its prerequisite"), F.IsWaiting(F.Chapter));
	return true;
}

/**
 * What a Step's objective reports is handled in the game that started the Step: its progress, a trigger it refused, a trigger it is
 * done with, a trigger it counted, and its completion. That game's quest manager listens to the objective. The Step used to listen,
 * and passed each report to the game that loaded the questline last.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AnObjectiveReportsToItsOwnGame,
	"SimpleQuest.NodeCall.AnObjectiveReportsToTheGameThatStartedItsStep", QuestStepGateTest::Flags)
bool FQuestNodeCall_AnObjectiveReportsToItsOwnGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FHears = UQuestStepGateTestListener;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	Second.Graph = First.Graph;

	// The second game loads the questline after the first, so it is the game each node last registered with.
	First.Register();
	Second.Register();
	for (FFixture* Game : { &First, &Second })
	{
		Game->Signals->SubscribeMessage<FQuestProgressEvent>(TAG_StepGate_Source, Game->Listener.Get(), &FHears::OnProgress);
		Game->Signals->SubscribeMessage<FQuestTriggerResponseEvent>(TAG_StepGate_Source, Game->Listener.Get(), &FHears::OnTriggerResponded);
		Game->Signals->SubscribeMessage<FQuestTriggerDeactivatedEvent>(TAG_StepGate_Source, Game->Listener.Get(), &FHears::OnTriggerDeactivated);
		Game->Signals->SubscribeMessage<FQuestTriggerSatisfiedEvent>(TAG_StepGate_Source, Game->Listener.Get(), &FHears::OnTriggerSatisfied);
	}

	First.RequestActivation(TAG_StepGate_Source);
	if (!TestTrue(TEXT("Source is Live in the first game, which activated it"), First.IsLive(TAG_StepGate_Source))) return false;
	UQuestStepGateTestObjective* Objective = First.ObjectiveOf(First.Source);
	if (!TestNotNull(TEXT("Source's live test objective"), Objective)) return false;

	Objective->ReportNow();
	Objective->RefuseTriggerNow();
	Objective->EndTriggerNow();
	Objective->CountTriggerNow();
	for (const TCHAR* Report : { TEXT("Progress"), TEXT("TriggerRefused"), TEXT("TriggerDeactivated"), TEXT("TriggerSatisfied") })
	{
		TestEqual(*FString::Printf(TEXT("times the first game heard %s from Source's objective"), Report), First.Listener->Count(Report), 1);
		TestEqual(*FString::Printf(TEXT("times the second game heard %s from Source's objective"), Report), Second.Listener->Count(Report), 0);
	}

	Objective->CompleteNow(TAG_StepGate_Done);
	TestTrue(TEXT("Source completed in the first game, where its objective completed"), First.IsCompleted(TAG_StepGate_Source));
	TestFalse(TEXT("Source completed in the second game"), Second.IsCompleted(TAG_StepGate_Source));
	return true;
}

/**
 * An objective that asks whether its progress is allowed is answered by the game that started its Step. Here the Step's prerequisite is
 * met in the second game only, and the Step runs in the first, so the first game refuses the progress and says why.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AnObjectiveAsksItsOwnGame,
	"SimpleQuest.NodeCall.AnObjectiveAsksTheGameThatStartedItsStepWhetherProgressIsAllowed", QuestStepGateTest::Flags)
bool FQuestNodeCall_AnObjectiveAsksItsOwnGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	Second.Graph = First.Graph;
	FAccess::SetGateMode(First.Gated, EPrerequisiteGateMode::GatesProgression);
	FAccess::Prerequisites(First.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	First.Register();
	Second.Register();
	Second.WorldState->AddFact(TAG_StepGate_DoorOpen);

	if (!First.StartLive(*this, First.Gated)) return false;
	UQuestStepGateTestObjective* Objective = First.ObjectiveOf(First.Gated);
	if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;

	TestFalse(TEXT("progress the objective asked for was allowed, with the door shut in the game Gated runs in"), Objective->RequestNow());
	TestEqual(TEXT("times the first game said the prerequisite was unmet"),
		First.Listener->RefusalsFor(EQuestActivationBlocker::PrereqUnmet), 1);
	TestEqual(TEXT("times the second game said anything was refused"), Second.Listener->RefusalReasons.Num(), 0);

	First.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestTrue(TEXT("progress the objective asked for was allowed once the door opened in the game Gated runs in"), Objective->RequestNow());
	return true;
}

/**
 * A Quest that is activated again once its prerequisite is met starts, and stops waiting. A Quest that waits on a fact being absent is
 * not woken when the fact goes away, so the next activation is what starts it. The wait its first activation left used to stay, so
 * the Quest counted as waiting while it ran, and that is what a save goes by to decide what waits after a load.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_AQuestActivatedAgainStopsWaiting,
	"SimpleQuest.StepGate.AWaitingQuestActivatedAgainWithItsPrerequisiteMetStopsWaiting", QuestStepGateTest::Flags)
bool FQuestStepGate_AQuestActivatedAgainStopsWaiting::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FChapterFixture F;
	if (!F.Build(*this)) return false;
	FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
	FPrerequisiteExpression& Reads = FAccess::Prerequisites(F.Chapter);
	const int32 NotIndex = Reads.AddNot();
	Reads.AddCombinatorChild(NotIndex, Reads.AddFactLeaf(TAG_StepGate_DoorOpen));
	Reads.RootIndex = NotIndex;
	F.Register();

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	F.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Chapter waits while the door is open"), F.IsWaiting(F.Chapter))) return false;
	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	// Chapter starts Inner each time it starts, so Inner's starts count Chapter's.
	if (!TestEqual(TEXT("times Chapter has started Inner when the door shuts, which a Quest is not woken by"), F.StartsOf(TAG_StepGate_Inner), 0))
	{
		return false;
	}

	F.RequestActivation(TAG_StepGate_Chapter);
	TestEqual(TEXT("times Chapter has started Inner once Chapter is activated again"), F.StartsOf(TAG_StepGate_Inner), 1);
	TestFalse(TEXT("Chapter still counts as waiting on its prerequisite"), F.IsWaiting(F.Chapter));

	// The door is what the wait listened to.
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("times Chapter has started Inner after the door opened and shut again"), F.StartsOf(TAG_StepGate_Inner), 1);
	return true;
}

/**
 * An objective's world is the world of the game that started its Step, so a Blueprint objective's nodes act in that game. The Step
 * itself is shared by every game that loads the questline and has no world. An objective used to get its world from the Step, which
 * gave it the world of the game that loaded the questline last.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AnObjectivesWorldIsItsOwnGames,
	"SimpleQuest.NodeCall.AnObjectivesWorldIsTheWorldOfTheGameThatStartedItsStep", QuestStepGateTest::Flags)
bool FQuestNodeCall_AnObjectivesWorldIsItsOwnGames::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	Second.Graph = First.Graph;

	// The second game loads the questline after the first.
	First.Register();
	Second.Register();
	if (!TestTrue(TEXT("the two games have different worlds"), First.World.GetTestWorld() != Second.World.GetTestWorld())) return false;

	First.RequestActivation(TAG_StepGate_Source);
	UQuestStepGateTestObjective* Objective = First.ObjectiveOf(First.Source);
	if (!TestNotNull(TEXT("Source's live test objective"), Objective)) return false;
	TestTrue(TEXT("the objective's world is the first game's, which started Source"), Objective->GetWorld() == First.World.GetTestWorld());
	TestNull(TEXT("the world Source, a Step both games share, says it is in"), First.Source->GetWorld());

	// The same for a Step the second game starts.
	Second.RequestActivation(TAG_StepGate_Gated);
	UQuestStepGateTestObjective* Other = Second.ObjectiveOf(First.Gated);
	if (!TestNotNull(TEXT("Gated's live test objective"), Other)) return false;
	TestTrue(TEXT("the objective's world is the second game's, which started Gated"), Other->GetWorld() == Second.World.GetTestWorld());
	return true;
}

/**
 * What a game knows about a placement is kept by that game, not on the node the games share. Here the first game starts a Step and ends
 * it. That used to be written on the Step itself, so the second game took its own start of the Step for one that had already been
 * ended, and called it off: the Step went Live there, and STARTED never went out.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_OneGameEndingAStepLeavesTheOthersStartAlone,
	"SimpleQuest.NodeCall.OneGameEndingAStepDoesNotCallOffAnotherGamesStartOfIt", QuestStepGateTest::Flags)
bool FQuestNodeCall_OneGameEndingAStepLeavesTheOthersStartAlone::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	if (!First.StartLive(*this, First.Source)) return false;
	First.Deactivate(TAG_StepGate_Source);
	if (!TestFalse(TEXT("Source is still Live in the first game after it was deactivated there"), First.IsLive(TAG_StepGate_Source))) return false;

	Second.FollowByName({ TAG_StepGate_Source });
	if (!Second.StartLive(*this, First.Source)) return false;
	const int32 StartedHeard = Second.Listener->Sequence
		.FilterByPredicate([](const FString& Heard) { return Heard.EndsWith(TEXT(" Started")); }).Num();
	TestEqual(TEXT("times the second game announced that Source had started"), StartedHeard, 1);
	return true;
}

/**
 * Whether a Step was offered by a giver is something one game knows about it. Here the first game offers a Step that has an unmet
 * prerequisite, and the second game, which has no giver for it, starts it. With no giver a Step starts whatever its prerequisites say.
 * The offer used to be written on the Step itself, so the second game treated its own start as a give and made the Step wait.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AnOfferInOneGameIsNotAnOfferInAnother,
	"SimpleQuest.NodeCall.AStepOfferedInOneGameStartsWithoutAGiverInAnother", QuestStepGateTest::Flags)
bool FQuestNodeCall_AnOfferInOneGameIsNotAnOfferInAnother::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	Second.Graph = First.Graph;
	FAccess::Prerequisites(First.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	First.Register();
	Second.Register();

	// Only the first game has a giver for Gated.
	First.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Gated));
	First.RequestActivation(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated waits for its giver in the first game"), First.IsPendingGiver(TAG_StepGate_Gated))) return false;

	Second.RequestActivation(TAG_StepGate_Gated);
	TestTrue(TEXT("Gated is Live in the second game, which has no giver for it"), Second.IsLive(TAG_StepGate_Gated));
	TestFalse(TEXT("Gated waits on its prerequisite in the second game"), Second.IsWaiting(First.Gated));
	TestTrue(TEXT("Gated still waits for its giver in the first game"), First.IsPendingGiver(TAG_StepGate_Gated));
	return true;
}

/**
 * A start is counted, so what is left of a Quest's last run can be told from its next one. Nothing from outside ends a Quest that
 * completes, so its first run's start used to go on into the second run: it entered Nested again, which tried to start the Step that
 * was already running there.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_WhatIsLeftOfAQuestsLastRunStaysOutOfItsNextOne,
	"SimpleQuest.StepGate.AnEntryLeftOverFromAQuestsLastRunDoesNotEnterItsNextRun", QuestStepGateTest::Flags)
bool FQuestStepGate_WhatIsLeftOfAQuestsLastRunStaysOutOfItsNextOne::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FSaveFixture F;
	ON_SCOPE_EXIT { UQuestStepGateTestObjective::WhenStarted = nullptr; };
	if (!BuildLoopedChapter(*this, F)) return false;
	F.Register();
	F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested, TAG_StepGate_Deep });
	F.Signals->SubscribeMessage<FQuestActivationFailedEvent>(TAG_StepGate_Deep, F.Listener.Get(), &UQuestStepGateTestListener::OnActivationFailed);

	F.RequestActivation(TAG_StepGate_Chapter);

	// Preconditions: Chapter did complete and start again, and its second run is the one that is running.
	if (!TestEqual(TEXT("times Chapter completed"), F.Listener->Count(TEXT("Chapter Ended")), 1)
		|| !TestEqual(TEXT("times Inner started"), F.StartsOf(TAG_StepGate_Inner), 2)
		|| !TestTrue(TEXT("Inner is Live in Chapter's second run"), F.IsLive(TAG_StepGate_Inner))
		|| !TestTrue(TEXT("Deep is Live in Chapter's second run"), F.IsLive(TAG_StepGate_Deep)))
	{
		AddInfo(TEXT("heard: ") + F.Listener->SequenceText());
		return false;
	}

	TestEqual(TEXT("times Nested was entered"), F.StartsOf(TAG_StepGate_Nested), 1);
	TestEqual(TEXT("activations of Deep that were refused because it was already running"),
		F.Listener->ActivationFailuresFor(EQuestActivationBlocker::AlreadyLive), 0);
	return true;
}

/**
 * A Quest that is reached a second time while it is still starting has not started again. Gated and Source each lead to Chapter, and each
 * starts its own part of it. Source finishes from inside Chapter's ACTIVATED, before anything in Chapter runs. That is one more way
 * into the run Chapter is in, so it must not call off what the first arrival still has to start.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ASecondWayInWhileAQuestStartsIsNotANewRun,
	"SimpleQuest.StepGate.AQuestReachedAgainWhileItStartsStillStartsWhatItsFirstArrivalLeadsTo", QuestStepGateTest::Flags)
bool FQuestStepGate_ASecondWayInWhileAQuestStartsIsNotANewRun::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FSaveFixture F;
	if (!F.BuildUnwired(*this)) return false;
	FAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Chapter);
	FAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Chapter);
	FAccess::AddEntryFrom(F.Chapter, TAG_StepGate_Gated, TAG_StepGate_Done, TAG_StepGate_Inner);
	FAccess::AddEntryFrom(F.Chapter, TAG_StepGate_Source, TAG_StepGate_Done, TAG_StepGate_Nested);
	FAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
	F.Register();
	F.FollowByName({ TAG_StepGate_Chapter });
	if (!F.StartLive(*this, F.Gated) || !F.StartLive(*this, F.Source)) return false;

	F.Listener->Answers.Add(TEXT("Chapter Activated"), [this, &F]() { F.CompleteObjective(*this, F.Source); });
	if (!F.CompleteObjective(*this, F.Gated)) return false;

	// A precondition: both arrivals reached Chapter, the second before anything in it ran.
	if (!TestEqual(TEXT("arrivals in Chapter's history"), F.StartsOf(TAG_StepGate_Chapter), 2)) return false;

	TestTrue(TEXT("Inner, which Gated's arrival starts, is Live"), F.IsLive(TAG_StepGate_Inner));
	TestTrue(TEXT("Deep, which Source's arrival starts, is Live"), F.IsLive(TAG_StepGate_Deep));
	return true;
}

/**
 * Every run of a Step is counted when it starts, and the Step's record keeps the count. Completing is not counted, so the record still
 * names the run that completed until the next one starts.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_EachRunOfAStepIsCounted,
	"SimpleQuest.StepGate.AStepsRecordSaysWhenItsLatestRunStarted", QuestStepGateTest::Flags)
bool FQuestStepGate_EachRunOfAStepIsCounted::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture F;
	if (!F.Build(*this)) return false;
	FAccess::SetResettable(F.Gated, true);
	F.Register();
	TestEqual(TEXT("Gated's record before it has ever started"), FAccess::StartedAt(F.Manager, F.Gated), 0);

	if (!F.StartLive(*this, F.Gated)) return false;
	const int32 FirstRun = FAccess::StartedAt(F.Manager, F.Gated);
	TestTrue(TEXT("Gated's record says when its first run started"), FirstRun > 0);

	if (!F.CompleteObjective(*this, F.Gated) || !TestTrue(TEXT("Gated completed"), F.IsCompleted(TAG_StepGate_Gated))) return false;
	TestEqual(TEXT("Gated's record once that run has completed"), FAccess::StartedAt(F.Manager, F.Gated), FirstRun);

	if (!F.StartLive(*this, F.Gated)) return false;
	TestTrue(TEXT("Gated's second run started later than its first, by the counter"), FAccess::StartedAt(F.Manager, F.Gated) > FirstRun);
	return true;
}

/**
 * Two games can wait on the same Quest at the same time. Which tag a waiting Quest will start under, and the activations that reached
 * it while it waited, are what one game knows about it. Both used to be written on the Quest itself, which the games share: the first
 * game to meet its prerequisite started the Quest with both games' activations, and left the other game nothing to start it with.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_TwoGamesWaitOnOneQuest,
	"SimpleQuest.NodeCall.TwoGamesCanWaitOnTheSameQuestAtTheSameTime", QuestStepGateTest::Flags)
bool FQuestNodeCall_TwoGamesWaitOnOneQuest::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FChapterFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	FQuestStepGateTestAccess::AddEntry(First.Chapter, TAG_StepGate_Inner);
	FQuestStepGateTestAccess::Prerequisites(First.Chapter).AddFactLeaf(TAG_StepGate_DoorOpen);
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	First.RequestActivation(TAG_StepGate_Chapter);
	Second.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("the first game is waiting on Chapter's prerequisite"), First.IsWaiting(First.Chapter))
		|| !TestTrue(TEXT("the second game is waiting on Chapter's prerequisite"), Second.IsWaiting(First.Chapter)))
	{
		return false;
	}

	First.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("times Chapter was entered in the first game, which activated it once"), First.StartsOf(TAG_StepGate_Chapter), 1);
	TestTrue(TEXT("Inner, which Chapter starts, is Live in the first game"), First.IsLive(TAG_StepGate_Inner));
	TestEqual(TEXT("times Chapter was entered in the second game, whose door is still shut"), Second.StartsOf(TAG_StepGate_Chapter), 0);
	TestTrue(TEXT("the second game is still waiting on Chapter's prerequisite"), Second.IsWaiting(First.Chapter));

	Second.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("times Chapter was entered in the second game, once its own door opened"), Second.StartsOf(TAG_StepGate_Chapter), 1);
	TestTrue(TEXT("Inner, which Chapter starts, is Live in the second game"), Second.IsLive(TAG_StepGate_Inner));
	TestEqual(TEXT("times Chapter was entered in the first game after that"), First.StartsOf(TAG_StepGate_Chapter), 1);
	return true;
}

/**
 * Which completion a Prerequisite Gate last passed on is what one game knows about it. A gate passes one completion on once, however
 * many wires bring it, and tells completions apart by the Step that completed and the quest time it completed at. Two games that have
 * played for the same length of time give the same Step's completion the same identity. The gate used to keep the last one on itself,
 * so the second game's gate took its own game's completion for one it had already passed on.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AGatePassesOnInEachGame,
	"SimpleQuest.NodeCall.APrerequisiteGateThatPassedACompletionOnInOneGamePassesItOnInAnother", QuestStepGateTest::Flags)
bool FQuestNodeCall_AGatePassesOnInEachGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	UQuestStepGateTestGate* Gate = nullptr;
	FAccess::SetAuthoredId(First.Source, FGuid::NewGuid());   // a completion with no authored Step behind it has no identity
	FAccess::WireOutcome(First.Source, TAG_StepGate_Done, First.AddUtility(TAG_StepGate_Questline, Gate));
	FAccess::WireForward(Gate, TAG_StepGate_Gated);
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	if (!First.StartLive(*this, First.Source) || !First.CompleteObjective(*this, First.Source)) return false;
	if (!TestEqual(TEXT("times Gated, which the gate leads to, has started in the first game"), First.StartsOf(TAG_StepGate_Gated), 1)) return false;

	if (!Second.StartLive(*this, First.Source) || !Second.CompleteObjective(*this, First.Source)) return false;
	TestEqual(TEXT("times Gated, which the gate leads to, has started in the second game"), Second.StartsOf(TAG_StepGate_Gated), 1);
	return true;
}

/**
 * Which completions a Quest has already answered to is what one game knows about it. A Quest that a completion inside it completes
 * answers to that completion once, however many of its tags bring it. The Quest used to keep those on itself, so with two games that
 * have played for the same length of time, the second game's Quest took its own Step's completion for one it had already answered to,
 * and never completed.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AQuestCompletesInEachGame,
	"SimpleQuest.NodeCall.AQuestThatAStepCompletedInOneGameIsCompletedByThatStepInAnother", QuestStepGateTest::Flags)
bool FQuestNodeCall_AQuestCompletesInEachGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FChapterFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	FAccess::SetAuthoredId(First.Inner, FGuid::NewGuid());   // a completion with no authored Step behind it has no identity
	FAccess::AddEntry(First.Chapter, TAG_StepGate_Inner);
	FAccess::WireExit(First.Inner, TAG_StepGate_Done, TAG_StepGate_Chapter);
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	if (!First.StartLive(*this, First.Chapter) || !First.CompleteObjective(*this, First.Inner)) return false;
	if (!TestTrue(TEXT("Chapter completed in the first game when Inner did"), First.IsCompleted(TAG_StepGate_Chapter))) return false;

	if (!Second.StartLive(*this, First.Chapter) || !Second.CompleteObjective(*this, First.Inner)) return false;
	TestTrue(TEXT("Chapter completed in the second game when Inner did there"), Second.IsCompleted(TAG_StepGate_Chapter));
	return true;
}

/**
 * A Quest that still waits in one game goes on recording there that it was refused, after it has started in another. Which tag a
 * waiting Quest was activated by is what one game knows about it, and the refusal is recorded under that tag. It used to be written on
 * the Quest itself, which the games share, and the first game to start the Quest cleared it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AWaitingQuestKeepsItsTagInEachGame,
	"SimpleQuest.NodeCall.AQuestStillWaitingInOneGameRecordsItsRefusalsAfterItStartsInAnother", QuestStepGateTest::Flags)
bool FQuestNodeCall_AWaitingQuestKeepsItsTagInEachGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	// Chapter needs the door open and Source done. Meeting one of the two wakes it, and it is refused again.
	FChapterFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	FAccess::AddEntry(First.Chapter, TAG_StepGate_Inner);
	FPrerequisiteExpression& Prerequisites = FAccess::Prerequisites(First.Chapter);
	const int32 AndIndex = Prerequisites.AddCombinator(EPrerequisiteExpressionType::And);
	Prerequisites.AddCombinatorChild(AndIndex, Prerequisites.AddFactLeaf(TAG_StepGate_DoorOpen));
	Prerequisites.AddCombinatorChild(AndIndex, Prerequisites.AddPathLeaf(TAG_StepGate_Source.GetTagName(), TAG_StepGate_Done.GetTagName()));
	Prerequisites.RootIndex = AndIndex;
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	First.RequestActivation(TAG_StepGate_Chapter);
	Second.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("both games are waiting on Chapter's prerequisites"),
		First.IsWaiting(First.Chapter) && Second.IsWaiting(First.Chapter))) return false;
	if (!TestEqual(TEXT("refused activations of Chapter on record in the second game, which activated it once"),
		Second.QuestState->GetRefusalHistory(TAG_StepGate_Chapter).Num(), 1)) return false;

	// The first game meets both, and Chapter starts there.
	First.WorldState->AddFact(TAG_StepGate_DoorOpen);
	if (!First.StartLive(*this, First.Source) || !First.CompleteObjective(*this, First.Source)) return false;
	if (!TestFalse(TEXT("the first game is waiting on Chapter once both its prerequisites were met there"),
		First.IsWaiting(First.Chapter))) return false;

	// The second game meets one of the two.
	Second.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestTrue(TEXT("the second game is still waiting on Chapter with one of its two prerequisites met"), Second.IsWaiting(First.Chapter));
	TestEqual(TEXT("refused activations of Chapter on record in the second game, once one of its two prerequisites was met there"),
		Second.QuestState->GetRefusalHistory(TAG_StepGate_Chapter).Num(), 2);
	return true;
}

/**
 * A Quest whose wait on its prerequisites is ended keeps nothing from that wait. Nested waits inside Chapter, and Chapter is resolved
 * from outside, which ends everything inside it. The activation Nested was waiting with belongs to the run that was ended: when Chapter
 * is entered again and Nested waits and starts, Nested is entered for the one activation that reached it since.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AWaitThatWasEndedLeavesNothing,
	"SimpleQuest.NodeCall.AQuestWhoseWaitWasEndedIsEnteredOnceWhenItWaitsAgainAndStarts", QuestStepGateTest::Flags)
bool FQuestNodeCall_AWaitThatWasEndedLeavesNothing::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FChapterFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
	FQuestStepGateTestAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
	FQuestStepGateTestAccess::Prerequisites(F.Nested).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();

	F.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Nested waits on its prerequisite"), F.IsWaiting(F.Nested))) return false;
	F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done);
	if (!TestFalse(TEXT("Nested still waits on its prerequisite once Chapter was resolved"), F.IsWaiting(F.Nested))) return false;

	F.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Nested waits on its prerequisite when Chapter is entered again"), F.IsWaiting(F.Nested))) return false;
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	if (!TestTrue(TEXT("Deep is Live once the door is open"), F.IsLive(TAG_StepGate_Deep))) return false;
	TestEqual(TEXT("times Nested was entered, which one activation has reached since its wait was ended"), F.StartsOf(TAG_StepGate_Nested), 1);
	return true;
}

/**
 * An activation that bypasses prerequisites starts a Quest whose prerequisite is unmet, and stops it waiting if an earlier activation
 * left it waiting. The prerequisite being met afterward does not start it a second time.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_ABypassStartsAWaitingQuest,
	"SimpleQuest.NodeCall.AnActivationThatBypassesPrerequisitesStartsAWaitingQuestAndStopsItWaiting", QuestStepGateTest::Flags)
bool FQuestNodeCall_ABypassStartsAWaitingQuest::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FChapterFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
	FQuestStepGateTestAccess::Prerequisites(F.Chapter).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();

	F.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Chapter waits on its prerequisite"), F.IsWaiting(F.Chapter))) return false;

	F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest,
		FQuestActivationRequestEvent(TAG_StepGate_Chapter, FQuestObjectiveActivationParams(), true));
	TestTrue(TEXT("Chapter is Live once an activation bypassed its prerequisite"), F.IsLive(TAG_StepGate_Chapter));
	TestFalse(TEXT("Chapter still waits on its prerequisite once it has started"), F.IsWaiting(F.Chapter));

	const int32 EnteredByTheBypass = F.StartsOf(TAG_StepGate_Chapter);
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("times Chapter was entered because the door opened after it had started"),
		F.StartsOf(TAG_StepGate_Chapter) - EnteredByTheBypass, 0);
	return true;
}

/**
 * One completion that reaches a Quest's exit by two wires completes the Quest once. Here Inner's outcome is wired to Chapter's exit, and
 * to a node that leads to the same exit.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AQuestCompletesOnceForOneCompletion,
	"SimpleQuest.NodeCall.OneCompletionThatReachesAQuestsExitByTwoWiresCompletesItOnce", QuestStepGateTest::Flags)
bool FQuestNodeCall_AQuestCompletesOnceForOneCompletion::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FChapterFixture F;
	if (!F.Build(*this)) return false;
	UQuestStepGateTestUtility* Through = nullptr;
	const FName ThroughKey = F.AddUtility(TAG_StepGate_Chapter, Through);
	FAccess::SetAuthoredId(F.Inner, FGuid::NewGuid());   // a compiled Step has an authored ID, which its events are known by
	FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
	FAccess::WireOutcome(F.Inner, TAG_StepGate_Done, ThroughKey);
	FAccess::WireForwardExit(Through, TAG_StepGate_Done, TAG_StepGate_Chapter);
	FAccess::WireExit(F.Inner, TAG_StepGate_Done, TAG_StepGate_Chapter);
	F.Register();

	F.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Inner is Live once Chapter has started"), F.IsLive(TAG_StepGate_Inner))) return false;
	if (!F.CompleteObjective(*this, F.Inner)) return false;
	if (!TestEqual(TEXT("times the node between Inner and the exit was reached"), Through->TimesActivated, 1)) return false;
	TestEqual(TEXT("times Chapter completed"), F.QuestState->GetResolutionHistory(TAG_StepGate_Chapter).Num(), 1);
	return true;
}

/**
 * What a Quest and a Prerequisite Gate remember of the completions they answered to goes when their run is ended from outside. Inner
 * completes Chapter, Chapter is entered again and resolved from outside, and then Inner completes it a third time: the same Step at the
 * same quest time as the first, which Chapter and the gate inside it would otherwise take for one they had answered to already.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AnsweredCompletionsGoWithTheRun,
	"SimpleQuest.NodeCall.AQuestResolvedFromOutsideIsCompletedInItsNextRunByTheStepThatCompletedItBefore", QuestStepGateTest::Flags)
bool FQuestNodeCall_AnsweredCompletionsGoWithTheRun::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	// A Quest that is replayed has the facts of its outcomes cleared, and FChapterFixture doesn't register those.
	FGameplayTag PathFacts[2];
	const FScopedFixtureGameplayTags PathTags(UE_PLUGIN_NAME, UE_MODULE_NAME, {
		{ PathFacts[0], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Path.StepGateFixture.Done") },
		{ PathFacts[1], TEXT("SimpleQuest.State.StepGateFixture.Chapter.Inner.Path.StepGateFixture.Done") } });

	FChapterFixture F;
	if (!F.Build(*this)) return false;
	UQuestStepGateTestGate* Gate = nullptr;
	UQuestStepGateTestUtility* Counter = nullptr;
	const FName GateKey = F.AddUtility(TAG_StepGate_Chapter, Gate);
	FAccess::WireForward(Gate, F.AddUtility(TAG_StepGate_Chapter, Counter));
	FAccess::SetAuthoredId(F.Inner, FGuid::NewGuid());
	FAccess::SetResettable(F.Chapter, true);
	FAccess::SetResettable(F.Inner, true);
	FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
	FAccess::WireOutcome(F.Inner, TAG_StepGate_Done, GateKey);
	FAccess::WireExit(F.Inner, TAG_StepGate_Done, TAG_StepGate_Chapter);
	F.Register();

	F.RequestActivation(TAG_StepGate_Chapter);
	if (!F.CompleteObjective(*this, F.Inner)) return false;
	const auto TimesCompleted = [&F]() { return F.QuestState->GetResolutionHistory(TAG_StepGate_Chapter).Num(); };
	if (!TestEqual(TEXT("times Chapter has completed once Inner completed it"), TimesCompleted(), 1)) return false;
	if (!TestEqual(TEXT("times the gate inside Chapter has passed Inner's completion on"), Counter->TimesActivated, 1)) return false;

	F.RequestActivation(TAG_StepGate_Chapter);
	F.Resolve(TAG_StepGate_Chapter, TAG_StepGate_Done);
	if (!TestEqual(TEXT("times Chapter has completed once it was resolved from outside"), TimesCompleted(), 2)) return false;

	F.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Inner is Live once Chapter is entered a third time"), F.IsLive(TAG_StepGate_Inner))) return false;
	if (!F.CompleteObjective(*this, F.Inner)) return false;
	TestEqual(TEXT("times Chapter has completed once Inner completed it again"), TimesCompleted(), 3);
	TestEqual(TEXT("times the gate inside Chapter has passed Inner's completion on, the second being after its run was ended"),
		Counter->TimesActivated, 2);
	return true;
}

/**
 * A Prerequisite Gate passes one completion on once when two wires bring it. Here Source's outcome is wired to the gate, and to a node
 * that leads to the gate. Nothing wakes the gate: it has no prerequisite.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AGatePassesOnOnceForTwoWires,
	"SimpleQuest.NodeCall.APrerequisiteGatePassesOneCompletionOnOnceWhenTwoWiresBringIt", QuestStepGateTest::Flags)
bool FQuestNodeCall_AGatePassesOnOnceForTwoWires::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture F;
	if (!F.Build(*this)) return false;
	UQuestStepGateTestGate* Gate = nullptr;
	UQuestStepGateTestUtility* Through = nullptr;
	UQuestStepGateTestUtility* Counter = nullptr;
	const FName GateKey = F.AddUtility(TAG_StepGate_Questline, Gate);
	const FName ThroughKey = F.AddUtility(TAG_StepGate_Questline, Through);
	FAccess::WireForward(Gate, F.AddUtility(TAG_StepGate_Questline, Counter));
	FAccess::WireForward(Through, GateKey);
	FAccess::SetAuthoredId(F.Source, FGuid::NewGuid());
	FAccess::WireOutcome(F.Source, TAG_StepGate_Done, GateKey);
	FAccess::WireOutcome(F.Source, TAG_StepGate_Done, ThroughKey);
	F.Register();

	if (!F.StartLive(*this, F.Source) || !F.CompleteObjective(*this, F.Source)) return false;
	if (!TestEqual(TEXT("times the node between Source and the gate was reached"), Through->TimesActivated, 1)) return false;
	TestEqual(TEXT("times the gate passed Source's completion on"), Counter->TimesActivated, 1);
	return true;
}

/**
 * Two games can run the same Step at the same time. The objective a Step is running is what one game knows about it, and belongs to
 * that game. The Step used to hold it, and every game that runs the questline shares the Step: a second game that started the Step
 * took the first game's objective away, and the first game's completion was then worked out from the second game's objective.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_TwoGamesRunOneStep,
	"SimpleQuest.NodeCall.TwoGamesCanRunTheSameStepAtTheSameTime", QuestStepGateTest::Flags)
bool FQuestNodeCall_TwoGamesRunOneStep::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	if (!First.StartLive(*this, First.Source)) return false;
	UQuestStepGateTestObjective* FirstObjective = First.ObjectiveOf(First.Source);
	if (!TestNotNull(TEXT("the objective Source runs in the first game"), FirstObjective)) return false;
	TestTrue(TEXT("the first game's objective belongs to that game's quest manager, not to the Step both games share"),
		FirstObjective->GetTypedOuter<UQuestManagerSubsystem>() == First.Manager);

	if (!Second.StartLive(*this, First.Source)) return false;
	UQuestStepGateTestObjective* SecondObjective = Second.ObjectiveOf(First.Source);
	if (!TestNotNull(TEXT("the objective Source runs in the second game"), SecondObjective)) return false;
	TestTrue(TEXT("each game runs an objective of its own"), FirstObjective != SecondObjective);
	TestTrue(TEXT("the first game still runs the objective it started, after the second game started Source"),
		First.ObjectiveOf(First.Source) == FirstObjective);

	FirstObjective->CompleteNow(TAG_StepGate_Done);
	TestTrue(TEXT("Source completed in the first game, whose objective completed"), First.IsCompleted(TAG_StepGate_Source));
	TestFalse(TEXT("Source completed in the second game, whose objective is still running"), Second.IsCompleted(TAG_StepGate_Source));
	TestTrue(TEXT("Source is still Live in the second game"), Second.IsLive(TAG_StepGate_Source));
	TestTrue(TEXT("the second game's objective has been told nothing about ending"),
		SecondObjective->GetDeactivationReason() == EQuestObjectiveDeactivationReason::Unspecified);
	TestTrue(TEXT("the second game still runs the objective it started, after the first game's completed"),
		Second.ObjectiveOf(First.Source) == SecondObjective);

	SecondObjective->CompleteNow(TAG_StepGate_Done);
	TestTrue(TEXT("Source completed in the second game once its own objective completed"), Second.IsCompleted(TAG_StepGate_Source));
	return true;
}

/**
 * Deactivating a Step in one game interrupts that game's objective, and leaves alone the one another game is running for the same
 * Step. It used to interrupt whichever objective the shared Step held, which was the one started last.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AStepDeactivatedInOneGameRunsOnInAnother,
	"SimpleQuest.NodeCall.AStepDeactivatedInOneGameKeepsItsObjectiveInAnother", QuestStepGateTest::Flags)
bool FQuestNodeCall_AStepDeactivatedInOneGameRunsOnInAnother::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	if (!First.StartLive(*this, First.Source)) return false;
	UQuestStepGateTestObjective* FirstObjective = First.ObjectiveOf(First.Source);
	if (!Second.StartLive(*this, First.Source)) return false;
	UQuestStepGateTestObjective* SecondObjective = Second.ObjectiveOf(First.Source);
	if (!TestNotNull(TEXT("the objective Source runs in the first game"), FirstObjective)
		|| !TestNotNull(TEXT("the objective Source runs in the second game"), SecondObjective))
	{
		return false;
	}

	First.Deactivate(TAG_StepGate_Source);
	TestFalse(TEXT("Source is Live in the first game, which deactivated it"), First.IsLive(TAG_StepGate_Source));
	TestEqual(TEXT("times the first game's objective was interrupted"), FirstObjective->Interruptions, 1);
	TestNull(TEXT("an objective for Source in the first game after that"), First.ObjectiveOf(First.Source));
	TestEqual(TEXT("times the second game's objective was interrupted"), SecondObjective->Interruptions, 0);
	TestTrue(TEXT("Source is still Live in the second game"), Second.IsLive(TAG_StepGate_Source));
	TestTrue(TEXT("the second game still runs the objective it started"), Second.ObjectiveOf(First.Source) == SecondObjective);

	SecondObjective->CompleteNow(TAG_StepGate_Done);
	TestTrue(TEXT("Source completed in the second game once its objective completed"), Second.IsCompleted(TAG_StepGate_Source));
	TestFalse(TEXT("Source completed in the first game, which deactivated it"), First.IsCompleted(TAG_StepGate_Source));
	return true;
}

/**
 * A Step that is deactivated in one game while it is still starting in another gets its objective in the game where it is starting.
 * A start that something ends before it has finished gets no objective, and the manager finds that out by counting how many times
 * the Step was interrupted. That count is one game's. The Step used to keep it, so an interruption in any game called off a start
 * in every other.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AStartIsCalledOffOnlyByItsOwnGame,
	"SimpleQuest.NodeCall.AStepDeactivatedInOneGameWhileItStartsInAnotherStillGetsItsObjectiveThere", QuestStepGateTest::Flags)
bool FQuestNodeCall_AStartIsCalledOffOnlyByItsOwnGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();
	if (!Second.StartLive(*this, First.Source)) return false;

	// The first game's STARTED goes out before its objective is made. A subscriber to it deactivates the Step in the second game.
	First.FollowByName({ TAG_StepGate_Source });
	First.Listener->Answers.Add(TEXT("Source Started"), [&Second]() { Second.Deactivate(TAG_StepGate_Source); });
	if (!First.StartLive(*this, First.Source)) return false;

	TestFalse(TEXT("Source is Live in the second game, which deactivated it"), Second.IsLive(TAG_StepGate_Source));
	TestNull(TEXT("an objective for Source in the second game after that"), Second.ObjectiveOf(First.Source));
	UQuestStepGateTestObjective* FirstObjective = First.ObjectiveOf(First.Source);
	if (!TestNotNull(TEXT("the objective Source got in the first game, where nothing ended it"), FirstObjective)) return false;
	FirstObjective->CompleteNow(TAG_StepGate_Done);
	TestTrue(TEXT("Source completed in the first game once that objective completed"), First.IsCompleted(TAG_StepGate_Source));
	return true;
}

/**
 * A Step's events in one game carry what the Step was started with in that game. What a Step was started with is what one game knows
 * about it. The Step used to keep it, so starting the Step in a second game replaced what the first game's events went on to carry.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AStepsEventsCarryItsOwnGamesStart,
	"SimpleQuest.NodeCall.AStepsEventsInOneGameCarryWhatItWasStartedWithInThatGame", QuestStepGateTest::Flags)
bool FQuestNodeCall_AStepsEventsCarryItsOwnGamesStart::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	// The first game starts Gated with custom data. The second starts it with none.
	FQuestObjectiveActivationParams Details;
	Details.CustomData = FInstancedStruct::Make<FVector>(FVector::OneVector);
	First.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, Details));
	if (!TestTrue(TEXT("Gated went Live in the first game"), First.IsLive(TAG_StepGate_Gated))) return false;
	UQuestStepGateTestObjective* FirstObjective = First.ObjectiveOf(First.Gated);
	if (!TestNotNull(TEXT("the objective Gated runs in the first game"), FirstObjective)) return false;
	if (!Second.StartLive(*this, First.Gated)) return false;

	FirstObjective->CompleteNow(TAG_StepGate_Done);
	if (!TestEqual(TEXT("COMPLETED events for Gated in the first game"), First.Listener->Completions.Num(), 1)) return false;
	TestTrue(TEXT("the first game's COMPLETED carries the custom data Gated was started with there"),
		First.Listener->Completions[0].Payload.CustomData.IsValid());

	UQuestStepGateTestObjective* SecondObjective = Second.ObjectiveOf(First.Gated);
	if (!TestNotNull(TEXT("the objective Gated runs in the second game"), SecondObjective)) return false;
	SecondObjective->CompleteNow(TAG_StepGate_Done);
	if (!TestEqual(TEXT("COMPLETED events for Gated in the second game"), Second.Listener->Completions.Num(), 1)) return false;
	TestFalse(TEXT("the second game's COMPLETED carries custom data, which Gated was started without there"),
		Second.Listener->Completions[0].Payload.CustomData.IsValid());
	return true;
}

/**
 * A completion that one game is holding goes through with what that game's objective completed with. What an objective completed
 * with is kept until the completion goes through, and unmet prerequisites can hold a completion for as long as they stay unmet. The
 * Step used to keep it, so the same Step completing in another game in the meantime replaced it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AHeldCompletionKeepsItsOwnGamesDetails,
	"SimpleQuest.NodeCall.ACompletionHeldInOneGameGoesThroughWithWhatItsObjectiveCompletedWithThere", QuestStepGateTest::Flags)
bool FQuestNodeCall_AHeldCompletionKeepsItsOwnGamesDetails::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	FAccess::Prerequisites(First.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	// The first game's door is shut, so Gated's completion there is held.
	if (!First.StartLive(*this, First.Gated)) return false;
	UQuestStepGateTestObjective* FirstObjective = First.ObjectiveOf(First.Gated);
	if (!TestNotNull(TEXT("the objective Gated runs in the first game"), FirstObjective)) return false;
	FQuestObjectiveTriggerContext Details;
	Details.CustomTag = TAG_StepGate_Other;
	FirstObjective->CompleteNow(TAG_StepGate_Done, Details);
	if (!TestTrue(TEXT("the first game is holding Gated's completion"), First.IsHolding(TAG_StepGate_Gated))) return false;

	// The second game's door is open. Gated completes there at once, with no details.
	Second.WorldState->AddFact(TAG_StepGate_DoorOpen);
	if (!Second.StartLive(*this, First.Gated)) return false;
	UQuestStepGateTestObjective* SecondObjective = Second.ObjectiveOf(First.Gated);
	if (!TestNotNull(TEXT("the objective Gated runs in the second game"), SecondObjective)) return false;
	SecondObjective->CompleteNow(TAG_StepGate_Done);
	if (!TestEqual(TEXT("COMPLETED events for Gated in the second game"), Second.Listener->Completions.Num(), 1)) return false;
	TestFalse(TEXT("the second game's COMPLETED carries a custom tag, which its objective completed without"),
		Second.Listener->Completions[0].Payload.CompletionTrigger.CustomTag.IsValid());

	First.WorldState->AddFact(TAG_StepGate_DoorOpen);
	if (!TestEqual(TEXT("COMPLETED events for Gated in the first game once its door opened"), First.Listener->Completions.Num(), 1)) return false;
	TestTrue(TEXT("the first game's COMPLETED carries the custom tag its objective completed with"),
		First.Listener->Completions[0].Payload.CompletionTrigger.CustomTag == TAG_StepGate_Other);
	return true;
}

/**
 * A Step that ends keeps nothing of what it was started with. What a caller starts a Step with is kept while the Step runs, because
 * the Step's events carry it. Once the Step is deactivated, or its questline's run is ended, an event for that Step must not carry
 * the details of a start that is over.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AStepThatEndsKeepsNothingOfItsStart,
	"SimpleQuest.NodeCall.AStepThatEndsKeepsNothingOfWhatItWasStartedWith", QuestStepGateTest::Flags)
bool FQuestNodeCall_AStepThatEndsKeepsNothingOfItsStart::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	FQuestObjectiveActivationParams Details;
	Details.CustomData = FInstancedStruct::Make<FVector>(FVector::OneVector);
	const FQuestActivationRequestEvent StartWithDetails(TAG_StepGate_Gated, Details);

	F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, StartWithDetails);
	if (!TestTrue(TEXT("Gated went Live"), F.IsLive(TAG_StepGate_Gated))) return false;
	TestTrue(TEXT("Gated keeps the custom data it was started with while it runs"), F.Received(F.Gated).IncomingParams.CustomData.IsValid());
	F.Deactivate(TAG_StepGate_Gated);
	TestFalse(TEXT("Gated keeps the custom data it was started with once it is deactivated"),
		F.Received(F.Gated).IncomingParams.CustomData.IsValid());

	// A Step that completed is not deactivated, so ending the run is what clears it.
	F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, StartWithDetails);
	if (!TestTrue(TEXT("Gated went Live again"), F.IsLive(TAG_StepGate_Gated))) return false;
	if (!F.CompleteObjective(*this, F.Gated)) return false;
	FQuestStepGateTestAccess::EndQuestlineRun(F.Manager, F.Graph.Get());
	TestFalse(TEXT("Gated keeps the custom data it was started with once its questline's run is ended"),
		F.Received(F.Gated).IncomingParams.CustomData.IsValid());
	return true;
}

/**
 * An objective that completed is let go at the end of the frame it completed in. Until then the game goes on listening to it, so the
 * rest of the Blueprint chain that completed it still reaches the framework.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_ACompletedObjectiveIsReleasedAtTheEndOfTheFrame,
	"SimpleQuest.NodeCall.AnObjectiveThatCompletedIsReleasedAtTheEndOfThatFrame", QuestStepGateTest::Flags)
bool FQuestNodeCall_ACompletedObjectiveIsReleasedAtTheEndOfTheFrame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	if (!F.StartLive(*this, F.Gated)) return false;
	const TStrongObjectPtr<UQuestStepGateTestObjective> Objective(F.ObjectiveOf(F.Gated));
	if (!TestTrue(TEXT("the objective Gated runs"), Objective.IsValid())) return false;

	Objective->CompleteNow(TAG_StepGate_Done);
	TestFalse(TEXT("the objective is released in the frame it completed in"), Objective->IsReleased());
	F.World.GetTestWorld()->GetTimerManager().Tick(0.1f);
	TestTrue(TEXT("the objective is released once that frame has ended"), Objective->IsReleased());
	TestNull(TEXT("an objective the game still holds for Gated"), F.LiveObjective(F.Gated));
	return true;
}

/**
 * A Step that Resolve Quest completes carries what it was started with, and passes on what its start came through. Resolve Quest ends
 * the Step first, which clears what the Step was started with, and then completes it, so the manager keeps the Step's start aside
 * across the two.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AResolvedStepCompletesWithItsStart,
	"SimpleQuest.NodeCall.AStepThatResolveQuestCompletesCarriesWhatItWasStartedWith", QuestStepGateTest::Flags)
bool FQuestNodeCall_AResolvedStepCompletesWithItsStart::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Source);
	F.Register();
	FQuestObjectiveActivationParams Details;
	Details.CustomData = FInstancedStruct::Make<FVector>(FVector::OneVector);
	Details.OriginChain.Add(TAG_StepGate_Other);
	F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, Details));
	if (!TestTrue(TEXT("Gated went Live"), F.IsLive(TAG_StepGate_Gated))) return false;

	F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
	if (!TestEqual(TEXT("COMPLETED events for Gated"), F.Listener->Completions.Num(), 1)) return false;
	TestTrue(TEXT("COMPLETED carries the custom data Gated was started with"), F.Listener->Completions[0].Payload.CustomData.IsValid());
	if (!TestTrue(TEXT("Source went Live"), F.IsLive(TAG_StepGate_Source))) return false;
	TestTrue(TEXT("Source's start lists what Gated's start came through"),
		F.Received(F.Source).IncomingParams.OriginChain.Contains(TAG_StepGate_Other));
	return true;
}

/**
 * A save made while an objective cleans up after completing is loaded, and its Step completes with everything the objective completed
 * with. The objective is not saved once it has completed, so the save carries the outcome, what the objective completed with, what it
 * passed on to the next Step, and what the Step was started with.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_ASaveFromAnObjectivesCleanupKeepsItsCompletion,
	"SimpleQuest.NodeCall.ASaveMadeWhileAnObjectiveCleansUpCompletesItsStepWithWhatTheObjectiveCompletedWith", QuestStepGateTest::Flags)
bool FQuestNodeCall_ASaveFromAnObjectivesCleanupKeepsItsCompletion::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	const auto SetUp = [this](FFixture& F)
	{
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Source);
		return true;
	};
	FSimpleQuestSaveSnapshot Save;
	{
		FFixture F;
		if (!SetUp(F)) return false;
		F.Register();
		// A completion event says who completed the Step, and not who started it, so what shows that the Step's start was kept is the
		// next Step's start: it lists everything the completing Step's start came through.
		FQuestObjectiveActivationParams StartedWith;
		StartedWith.OriginChain.Add(TAG_StepGate_Other);
		F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, StartedWith));
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
		if (!TestNotNull(TEXT("the objective Gated runs before the save"), Objective)) return false;
		Objective->WhenCompleted = [&]() { Save = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld()); };
		FQuestObjectiveTriggerContext CompletedWith;
		CompletedWith.CustomTag = TAG_StepGate_Other;
		FQuestObjectiveActivationParams PassedOn;
		PassedOn.CustomTag = TAG_StepGate_Other;
		Objective->CompleteNow(TAG_StepGate_Done, CompletedWith, PassedOn);
	}

	FFixture F;
	if (!SetUp(F)) return false;
	F.NameItsQuestline(Save);
	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
	F.Restore();
	TestTrue(TEXT("Gated completed with the saved outcome once loaded"), F.QuestState->HasResolvedWith(TAG_StepGate_Gated, TAG_StepGate_Done));
	if (!TestEqual(TEXT("COMPLETED events for Gated once loaded"), F.Listener->Completions.Num(), 1)) return false;
	TestTrue(TEXT("COMPLETED carries the custom tag the objective completed with before the save"),
		F.Listener->Completions[0].Payload.CompletionTrigger.CustomTag == TAG_StepGate_Other);
	if (!TestTrue(TEXT("Source went Live once loaded"), F.IsLive(TAG_StepGate_Source))) return false;
	TestTrue(TEXT("Source's start lists what Gated's start came through before the save"),
		F.Received(F.Source).IncomingParams.OriginChain.Contains(TAG_StepGate_Other));
	TestTrue(TEXT("Source was started with the custom tag the objective passed on before the save"),
		F.Received(F.Source).IncomingParams.CustomTag == TAG_StepGate_Other);
	return true;
}

/**
 * A save made while Resolve Quest ends a Step's objective is loaded, and the Step completes and passes on what its start came
 * through. The objective is gone by then and the completion is still to come, so the save carries what the Step was started with.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_ASaveDuringResolveQuestKeepsTheStepsStart,
	"SimpleQuest.NodeCall.ASaveMadeWhileResolveQuestEndsAStepsObjectiveCompletesTheStepWithWhatItsStartCameThrough", QuestStepGateTest::Flags)
bool FQuestNodeCall_ASaveDuringResolveQuestKeepsTheStepsStart::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	const auto SetUp = [this](FFixture& F)
	{
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Source);
		return true;
	};
	FSimpleQuestSaveSnapshot Save;
	{
		FFixture F;
		if (!SetUp(F)) return false;
		F.Register();
		FQuestObjectiveActivationParams StartedWith;
		StartedWith.OriginChain.Add(TAG_StepGate_Other);
		F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, StartedWith));
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
		if (!TestNotNull(TEXT("the objective Gated runs before the save"), Objective)) return false;
		Objective->WhenInterrupted = [&]() { Save = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld()); };
		F.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
	}

	FFixture F;
	if (!SetUp(F)) return false;
	F.NameItsQuestline(Save);
	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
	F.Restore();
	TestTrue(TEXT("Gated completed with the outcome Resolve Quest gave once loaded"),
		F.QuestState->HasResolvedWith(TAG_StepGate_Gated, TAG_StepGate_Done));
	if (!TestTrue(TEXT("Source went Live once loaded"), F.IsLive(TAG_StepGate_Source))) return false;
	TestTrue(TEXT("Source's start lists what Gated's start came through before the save"),
		F.Received(F.Source).IncomingParams.OriginChain.Contains(TAG_StepGate_Other));
	return true;
}

/**
 * A save made while a Step starts is loaded into a game that had ended that Step before, and the Step gets its objective. A start
 * is called off when the Step was ended since it began, which the manager tells by counting the times each Step was ended. That
 * count is not saved, so a start that a load brings back is measured from the count the loading game has.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_ALoadedStartIsMeasuredFromTheLoadingGame,
	"SimpleQuest.NodeCall.ASaveMadeWhileAStepStartsGivesItItsObjectiveInAGameThatEndedThatStepBefore", QuestStepGateTest::Flags)
bool FQuestNodeCall_ALoadedStartIsMeasuredFromTheLoadingGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.FollowByName({ TAG_StepGate_Gated });
	F.Register();
	if (!F.StartLive(*this, F.Gated)) return false;
	F.Deactivate(TAG_StepGate_Gated);

	// Saved from inside STARTED, which the manager publishes before it starts the Step's objective.
	FSimpleQuestSaveSnapshot Save;
	F.Listener->Answers.Add(TEXT("Gated Started"), [&]() { Save = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld()); });
	FQuestObjectiveActivationParams Details;
	Details.CustomData = FInstancedStruct::Make<FVector>(FVector::OneVector);
	F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, Details));
	if (!TestNotNull(TEXT("the objective Gated runs before the save is loaded"), F.ObjectiveOf(F.Gated))) return false;

	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
	F.Restore();
	UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
	if (!TestNotNull(TEXT("the objective Gated runs once the save is loaded"), Objective)) return false;
	const int32 CompletionsBefore = F.Listener->Completions.Num();
	Objective->CompleteNow(TAG_StepGate_Done);
	if (!TestTrue(TEXT("Gated completed once the save was loaded"), F.Listener->Completions.Num() > CompletionsBefore)) return false;
	TestTrue(TEXT("COMPLETED carries the custom data Gated was started with before the save"),
		F.Listener->Completions.Last().Payload.CustomData.IsValid());
	return true;
}

/**
 * A save made after a Step was ended while it started is loaded, and the Step gets no objective. The start is still on the manager's
 * list when the save is made, and the count that says the Step was ended since is not saved, so the save says so itself.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_ASavedStartThatWasCalledOffStaysCalledOff,
	"SimpleQuest.NodeCall.ASaveMadeAfterAStepWasEndedWhileItStartedGivesItNoObjectiveWhenLoaded", QuestStepGateTest::Flags)
bool FQuestNodeCall_ASavedStartThatWasCalledOffStaysCalledOff::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FSimpleQuestSaveSnapshot Save;
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.FollowByName({ TAG_StepGate_Gated });
		F.Register();
		F.Listener->Answers.Add(TEXT("Gated Started"), [&]()
		{
			F.Deactivate(TAG_StepGate_Gated);
			Save = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld());
		});
		F.RequestActivation(TAG_StepGate_Gated);
		if (!TestNull(TEXT("an objective for Gated in the game that made the save"), F.LiveObjective(F.Gated))) return false;
	}

	FFixture F;
	if (!F.Build(*this)) return false;
	F.NameItsQuestline(Save);
	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
	F.Restore();
	TestNull(TEXT("an objective for Gated once the save is loaded"), F.LiveObjective(F.Gated));
	TestFalse(TEXT("Gated is Live once the save is loaded"), F.IsLive(TAG_StepGate_Gated));
	return true;
}

/**
 * Restoring a questline a second time leaves a running Step the objective it has. A game can ask for its questlines to be restored
 * more than once after one load, and the objective the first restore brought back has the saved progress.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_ASecondRestoreKeepsTheObjective,
	"SimpleQuest.NodeCall.RestoringAQuestlineASecondTimeLeavesARunningStepTheObjectiveItHas", QuestStepGateTest::Flags)
bool FQuestNodeCall_ASecondRestoreKeepsTheObjective::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FSimpleQuestSaveSnapshot Save;
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		if (!F.StartLive(*this, F.Gated)) return false;
		Save = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld());
	}

	FFixture F;
	if (!F.Build(*this)) return false;
	F.NameItsQuestline(Save);
	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Save, false);
	F.Restore();
	const UQuestObjective* Restored = F.LiveObjective(F.Gated);
	if (!TestNotNull(TEXT("the objective Gated runs once the save is loaded"), Restored)) return false;
	F.Restore();
	TestTrue(TEXT("Gated runs the same objective after its questline is restored a second time"), F.LiveObjective(F.Gated) == Restored);
	return true;
}

/**
 * A Prerequisite Gate that waits in two games passes on, in each, what reached it there. What a node was activated with is what one
 * game knows about it, and a node that waits keeps it for as long as it waits. The node used to keep it on itself, and every game that
 * runs the questline shares the node: the game that reached the gate last replaced what the first game's gate went on to pass on.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AWaitingGatePassesOnItsOwnGamesActivation,
	"SimpleQuest.NodeCall.APrerequisiteGateWaitingInTwoGamesPassesOnWhatReachedItInEach", QuestStepGateTest::Flags)
bool FQuestNodeCall_AWaitingGatePassesOnItsOwnGamesActivation::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	UQuestStepGateTestGate* Gate = nullptr;
	FAccess::SetAuthoredId(First.Source, FGuid::NewGuid());   // a completion with no authored Step behind it has no identity
	FAccess::WireOutcome(First.Source, TAG_StepGate_Done, First.AddUtility(TAG_StepGate_Questline, Gate));
	FAccess::WireForward(Gate, TAG_StepGate_Gated);
	FAccess::Prerequisites(Gate).AddFactLeaf(TAG_StepGate_DoorOpen);
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	// Source completes in both games, and only the first game's completion passes a custom tag on. Both doors are shut, so both gates wait.
	if (!First.StartLive(*this, First.Source) || !Second.StartLive(*this, First.Source)) return false;
	UQuestStepGateTestObjective* FirstObjective = First.ObjectiveOf(First.Source);
	UQuestStepGateTestObjective* SecondObjective = Second.ObjectiveOf(First.Source);
	if (!TestNotNull(TEXT("the objective Source runs in the first game"), FirstObjective)
		|| !TestNotNull(TEXT("the objective Source runs in the second game"), SecondObjective))
	{
		return false;
	}
	FQuestObjectiveActivationParams PassedOn;
	PassedOn.CustomTag = TAG_StepGate_Other;
	FirstObjective->CompleteNow(TAG_StepGate_Done, FQuestObjectiveTriggerContext(), PassedOn);
	SecondObjective->CompleteNow(TAG_StepGate_Done);
	if (!TestTrue(TEXT("the first game's gate waits on its prerequisite"), First.IsWaiting(Gate))
		|| !TestTrue(TEXT("the second game's gate waits on its prerequisite"), Second.IsWaiting(Gate)))
	{
		return false;
	}

	First.WorldState->AddFact(TAG_StepGate_DoorOpen);
	if (!TestTrue(TEXT("Gated is Live in the first game once its door opened"), First.IsLive(TAG_StepGate_Gated))) return false;
	TestTrue(TEXT("Gated was started in the first game with the custom tag that Source's completion passed on there"),
		First.Received(First.Gated).IncomingParams.CustomTag == TAG_StepGate_Other);
	TestFalse(TEXT("the first game still has a custom tag for Gated to start with, once Gated has started"),
		FAccess::WaitingWith(First.Manager, First.Gated).IncomingParams.CustomTag.IsValid());
	TestFalse(TEXT("Gated is Live in the second game, whose door is still shut"), Second.IsLive(TAG_StepGate_Gated));

	Second.WorldState->AddFact(TAG_StepGate_DoorOpen);
	if (!TestTrue(TEXT("Gated is Live in the second game once its own door opened"), Second.IsLive(TAG_StepGate_Gated))) return false;
	TestFalse(TEXT("Gated was started in the second game with a custom tag, which Source's completion passed on without there"),
		Second.Received(First.Gated).IncomingParams.CustomTag.IsValid());
	return true;
}

/**
 * Ending a questline's run in one game leaves what a waiting node has in another. Ending a run clears what each node in it was
 * activated with. That used to be on the node itself, so one game ending its run took away what the same node was waiting with in
 * another game, and the node went on to pass on nothing.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_EndingARunLeavesAnotherGamesWaitingNode,
	"SimpleQuest.NodeCall.EndingAQuestlinesRunInOneGameLeavesWhatAWaitingNodeHasInAnother", QuestStepGateTest::Flags)
bool FQuestNodeCall_EndingARunLeavesAnotherGamesWaitingNode::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	UQuestStepGateTestGate* Gate = nullptr;
	FAccess::WireOutcome(First.Source, TAG_StepGate_Done, First.AddUtility(TAG_StepGate_Questline, Gate));
	FAccess::WireForward(Gate, TAG_StepGate_Gated);
	FAccess::Prerequisites(Gate).AddFactLeaf(TAG_StepGate_DoorOpen);
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	// The first game's gate waits with the custom tag that Source's completion passed on.
	if (!First.StartLive(*this, First.Source)) return false;
	UQuestStepGateTestObjective* FirstObjective = First.ObjectiveOf(First.Source);
	if (!TestNotNull(TEXT("the objective Source runs in the first game"), FirstObjective)) return false;
	FQuestObjectiveActivationParams PassedOn;
	PassedOn.CustomTag = TAG_StepGate_Other;
	FirstObjective->CompleteNow(TAG_StepGate_Done, FQuestObjectiveTriggerContext(), PassedOn);
	if (!TestTrue(TEXT("the first game's gate waits on its prerequisite"), First.IsWaiting(Gate))) return false;

	// The second game starts the questline and ends its run.
	if (!Second.StartLive(*this, First.Source)) return false;
	FAccess::EndQuestlineRun(Second.Manager, Second.Graph.Get());
	if (!TestFalse(TEXT("Source is Live in the second game once its run is ended"), Second.IsLive(TAG_StepGate_Source))) return false;

	First.WorldState->AddFact(TAG_StepGate_DoorOpen);
	if (!TestTrue(TEXT("Gated is Live in the first game once its door opened"), First.IsLive(TAG_StepGate_Gated))) return false;
	TestTrue(TEXT("Gated was started in the first game with the custom tag that Source's completion passed on there"),
		First.Received(First.Gated).IncomingParams.CustomTag == TAG_StepGate_Other);
	return true;
}

/**
 * A Step that two games have offered keeps, in each, what it was activated with there. An offered Step waits for its giver with
 * what activated it, and Resolve Quest completes it with that. The Step used to keep it on itself, so the game that offered the Step
 * last replaced what the first game's completion went on to carry.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AnOfferedStepKeepsItsOwnGamesActivation,
	"SimpleQuest.NodeCall.AStepOfferedInTwoGamesKeepsWhatItWasActivatedWithInEach", QuestStepGateTest::Flags)
bool FQuestNodeCall_AnOfferedStepKeepsItsOwnGamesActivation::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture First;
	FFixture Second;
	if (!First.Build(*this) || !Second.Build(*this)) return false;
	Second.Graph = First.Graph;
	First.Register();
	Second.Register();

	// Both games have a giver for Gated. Only the first activates it with custom data.
	FQuestObjectiveActivationParams Details;
	Details.CustomData = FInstancedStruct::Make<FVector>(FVector::OneVector);
	First.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Gated));
	Second.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Gated));
	First.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, Details));
	Second.RequestActivation(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated waits for its giver in the first game"), First.IsPendingGiver(TAG_StepGate_Gated))
		|| !TestTrue(TEXT("Gated waits for its giver in the second game"), Second.IsPendingGiver(TAG_StepGate_Gated)))
	{
		return false;
	}

	First.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
	if (!TestEqual(TEXT("COMPLETED events for Gated in the first game"), First.Listener->Completions.Num(), 1)) return false;
	TestTrue(TEXT("the first game's COMPLETED carries the custom data Gated was activated with there"),
		First.Listener->Completions[0].Payload.CustomData.IsValid());
	TestTrue(TEXT("the first game's history of Gated has the custom data it was activated with there"),
		First.QuestState->GetLastActivationParamsSnapshot(TAG_StepGate_Gated).CustomData.IsValid());
	TestFalse(TEXT("the first game still has custom data for Gated to start with, once Gated has completed"),
		FQuestStepGateTestAccess::WaitingWith(First.Manager, First.Gated).IncomingParams.CustomData.IsValid());

	Second.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
	if (!TestEqual(TEXT("COMPLETED events for Gated in the second game"), Second.Listener->Completions.Num(), 1)) return false;
	TestFalse(TEXT("the second game's COMPLETED carries custom data, which Gated was activated without there"),
		Second.Listener->Completions[0].Payload.CustomData.IsValid());
	return true;
}

/**
 * A node that waits on its prerequisite when the game is saved starts, once the save is loaded, with what reached it. What a waiting
 * node was activated with is on its game's record of the node, which is not saved. The save takes a copy of it, and loading the save
 * puts that copy on the loading game's record.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AWaitingNodeKeepsItsActivationAcrossASave,
	"SimpleQuest.NodeCall.ANodeWaitingOnItsPrerequisiteWhenTheGameIsSavedStartsWithWhatReachedItOnceLoaded", QuestStepGateTest::Flags)
bool FQuestNodeCall_AWaitingNodeKeepsItsActivationAcrossASave::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture Saving;
	FFixture Loading;
	if (!Saving.Build(*this) || !Loading.Build(*this)) return false;
	UQuestStepGateTestGate* Gate = nullptr;
	FAccess::SetAuthoredId(Saving.Source, FGuid::NewGuid());   // a completion with no authored Step behind it has no identity
	FAccess::WireOutcome(Saving.Source, TAG_StepGate_Done, Saving.AddUtility(TAG_StepGate_Questline, Gate));
	FAccess::WireForward(Gate, TAG_StepGate_Gated);
	FAccess::Prerequisites(Gate).AddFactLeaf(TAG_StepGate_DoorOpen);
	Loading.Graph = Saving.Graph;
	Saving.Register();

	if (!Saving.StartLive(*this, Saving.Source)) return false;
	UQuestStepGateTestObjective* Objective = Saving.ObjectiveOf(Saving.Source);
	if (!TestNotNull(TEXT("the objective Source runs in the game that makes the save"), Objective)) return false;
	FQuestObjectiveActivationParams PassedOn;
	PassedOn.CustomTag = TAG_StepGate_Other;
	Objective->CompleteNow(TAG_StepGate_Done, FQuestObjectiveTriggerContext(), PassedOn);
	if (!TestTrue(TEXT("the gate waits on its prerequisite in the game that makes the save"), Saving.IsWaiting(Gate))) return false;

	const FSimpleQuestSaveSnapshot Save = USimpleQuestBlueprintLibrary::CaptureQuestState(Saving.World.GetTestWorld());
	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(Loading.World.GetTestWorld(), Save, false);
	Loading.Restore();
	if (!TestTrue(TEXT("the gate waits on its prerequisite in the game that loaded the save"), Loading.IsWaiting(Gate))) return false;

	Loading.WorldState->AddFact(TAG_StepGate_DoorOpen);
	if (!TestTrue(TEXT("Gated is Live in the game that loaded the save once its door opened"), Loading.IsLive(TAG_StepGate_Gated))) return false;
	TestTrue(TEXT("Gated was started there with the custom tag that Source's completion passed on before the save"),
		Loading.Received(Saving.Gated).IncomingParams.CustomTag == TAG_StepGate_Other);
	return true;
}

/**
 * A Step that waits for its giver when the game is saved completes, once the save is loaded, with what it was activated with. The
 * save keeps what an offered Step was activated with, and loading it puts that on the loading game's record of the Step.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AnOfferedStepKeepsItsActivationAcrossASave,
	"SimpleQuest.NodeCall.AStepOfferedWhenTheGameIsSavedCompletesWithWhatItWasActivatedWithOnceLoaded", QuestStepGateTest::Flags)
bool FQuestNodeCall_AnOfferedStepKeepsItsActivationAcrossASave::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture Saving;
	FFixture Loading;
	if (!Saving.Build(*this) || !Loading.Build(*this)) return false;
	Loading.Graph = Saving.Graph;
	Saving.Register();

	FQuestObjectiveActivationParams Details;
	Details.CustomData = FInstancedStruct::Make<FVector>(FVector::OneVector);
	Saving.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Gated));
	Saving.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, Details));
	if (!TestTrue(TEXT("Gated waits for its giver in the game that makes the save"), Saving.IsPendingGiver(TAG_StepGate_Gated))) return false;

	const FSimpleQuestSaveSnapshot Save = USimpleQuestBlueprintLibrary::CaptureQuestState(Saving.World.GetTestWorld());
	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(Loading.World.GetTestWorld(), Save, false);
	Loading.Restore();
	if (!TestTrue(TEXT("Gated waits for its giver in the game that loaded the save"), Loading.IsPendingGiver(TAG_StepGate_Gated))) return false;

	Loading.Resolve(TAG_StepGate_Gated, TAG_StepGate_Done);
	if (!TestEqual(TEXT("COMPLETED events for Gated in the game that loaded the save"), Loading.Listener->Completions.Num(), 1)) return false;
	TestTrue(TEXT("COMPLETED carries the custom data Gated was activated with before the save"),
		Loading.Listener->Completions[0].Payload.CustomData.IsValid());
	return true;
}

/**
 * An activation that a hold keeps back starts its node, once the hold is released, with what it came with. A held activation takes
 * its own copy of what reached the node, from the game's record of the node.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AHeldActivationKeepsWhatItCameWith,
	"SimpleQuest.NodeCall.AnActivationThatAHoldKeepsBackStartsItsNodeWithWhatItCameWith", QuestStepGateTest::Flags)
bool FQuestNodeCall_AHeldActivationKeepsWhatItCameWith::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture F;
	if (!F.Build(*this)) return false;
	FAccess::SetAuthoredId(F.Source, FGuid::NewGuid());   // a completion with no authored Step behind it has no identity
	FAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Gated);
	F.Register();
	if (!F.StartLive(*this, F.Source)) return false;
	UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Source);
	if (!TestNotNull(TEXT("the objective Source runs"), Objective)) return false;

	const FQuestAdvancementHold Hold = FAccess::Hold(F.Manager, TAG_StepGate_Source);
	FQuestObjectiveActivationParams PassedOn;
	PassedOn.CustomTag = TAG_StepGate_Other;
	Objective->CompleteNow(TAG_StepGate_Done, FQuestObjectiveTriggerContext(), PassedOn);
	if (!TestFalse(TEXT("Gated is Live while a hold names Source"), F.IsLive(TAG_StepGate_Gated))) return false;

	FAccess::Release(F.Manager, Hold);
	if (!TestTrue(TEXT("Gated is Live once the hold on Source was released"), F.IsLive(TAG_StepGate_Gated))) return false;
	TestTrue(TEXT("Gated was started with the custom tag that Source's completion passed on while it was held"),
		F.Received(F.Gated).IncomingParams.CustomTag == TAG_StepGate_Other);
	return true;
}

/**
 * A Grant Rewards node passes on what it was activated with. Its rewards are granted one at a time, and the node passes its
 * activation on after the last. What it was activated with is carried from one of those to the next, and put back on the game's
 * record of the node before each.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AGrantRewardsNodePassesItsActivationOn,
	"SimpleQuest.NodeCall.AGrantRewardsNodePassesOnWhatItWasActivatedWith", QuestStepGateTest::Flags)
bool FQuestNodeCall_AGrantRewardsNodePassesItsActivationOn::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture F;
	if (!F.Build(*this)) return false;
	UQuestStepGateTestRewardNode* RewardNode = nullptr;
	UQuestStepGateTestReward* Reward = NewObject<UQuestStepGateTestReward>(F.Graph.Get());
	FAccess::SetAuthoredId(F.Source, FGuid::NewGuid());   // a completion with no authored Step behind it has no identity
	FAccess::WireOutcome(F.Source, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Questline, RewardNode));
	FAccess::AddReward(RewardNode, Reward);
	FAccess::WireForward(RewardNode, TAG_StepGate_Gated);
	F.Register();
	if (!F.StartLive(*this, F.Source)) return false;
	UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Source);
	if (!TestNotNull(TEXT("the objective Source runs"), Objective)) return false;

	FQuestObjectiveActivationParams PassedOn;
	PassedOn.CustomTag = TAG_StepGate_Other;
	Objective->CompleteNow(TAG_StepGate_Done, FQuestObjectiveTriggerContext(), PassedOn);
	TestEqual(TEXT("times the reward was granted"), Reward->TimesGranted(), 1);
	if (!TestTrue(TEXT("Gated is Live once the Grant Rewards node passed its activation on"), F.IsLive(TAG_StepGate_Gated))) return false;
	TestTrue(TEXT("Gated was started with the custom tag that Source's completion passed on to the Grant Rewards node"),
		F.Received(F.Gated).IncomingParams.CustomTag == TAG_StepGate_Other);
	return true;
}

/**
 * A Quest that is given starts with what it was activated with. An offered Quest waits for its giver with what activated it, and the
 * give carries that from the game's record of the Quest to its start.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_AGivenQuestStartsWithItsActivation,
	"SimpleQuest.NodeCall.AQuestThatIsGivenStartsWithWhatItWasActivatedWith", QuestStepGateTest::Flags)
bool FQuestNodeCall_AGivenQuestStartsWithItsActivation::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FChapterFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::SetAuthoredId(F.Source, FGuid::NewGuid());   // a completion with no authored Step behind it has no identity
	FQuestStepGateTestAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Chapter);
	F.Register();
	F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Chapter));
	if (!F.StartLive(*this, F.Source)) return false;
	UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Source);
	if (!TestNotNull(TEXT("the objective Source runs"), Objective)) return false;

	// Source's completion activates Chapter and passes a custom tag on to it. Chapter has a giver, so it waits.
	FQuestObjectiveActivationParams PassedOn;
	PassedOn.CustomTag = TAG_StepGate_Other;
	Objective->CompleteNow(TAG_StepGate_Done, FQuestObjectiveTriggerContext(), PassedOn);
	if (!TestTrue(TEXT("Chapter waits for its giver"), F.IsPendingGiver(TAG_StepGate_Chapter))) return false;

	F.Give(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Chapter started once it was given"), F.IsStarted(TAG_StepGate_Chapter))) return false;
	TestTrue(TEXT("Chapter's history says it started with the custom tag that Source's completion passed on to it"),
		F.QuestState->GetLatestEntry(TAG_StepGate_Chapter).ActivationParamsSnapshot.CustomTag == TAG_StepGate_Other);
	return true;
}

/**
 * Ending a questline's run leaves its waiting nodes nothing to start with. A node that waits keeps what activated it, and the end of
 * the run it waits in clears that from the game's record of the node.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_EndingARunClearsWhatItsNodesWaitWith,
	"SimpleQuest.NodeCall.EndingAQuestlinesRunLeavesItsWaitingNodesNothingToStartWith", QuestStepGateTest::Flags)
bool FQuestNodeCall_EndingARunClearsWhatItsNodesWaitWith::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture F;
	if (!F.Build(*this)) return false;
	UQuestStepGateTestGate* Gate = nullptr;
	FAccess::SetAuthoredId(F.Source, FGuid::NewGuid());   // a completion with no authored Step behind it has no identity
	FAccess::WireOutcome(F.Source, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Questline, Gate));
	FAccess::WireForward(Gate, TAG_StepGate_Gated);
	FAccess::Prerequisites(Gate).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	if (!F.StartLive(*this, F.Source)) return false;
	UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Source);
	if (!TestNotNull(TEXT("the objective Source runs"), Objective)) return false;

	FQuestObjectiveActivationParams PassedOn;
	PassedOn.CustomTag = TAG_StepGate_Other;
	Objective->CompleteNow(TAG_StepGate_Done, FQuestObjectiveTriggerContext(), PassedOn);
	// A precondition: the claim below would also pass for a gate that never got the custom tag.
	if (!TestTrue(TEXT("the gate waits with the custom tag that Source's completion passed on"),
		F.IsWaiting(Gate) && FAccess::WaitingWith(F.Manager, Gate).IncomingParams.CustomTag == TAG_StepGate_Other))
	{
		return false;
	}

	FAccess::EndQuestlineRun(F.Manager, F.Graph.Get());
	TestFalse(TEXT("the gate waits on its prerequisite once its questline's run is ended"), F.IsWaiting(Gate));
	TestFalse(TEXT("the gate still has a custom tag to start with once its questline's run is ended"),
		FAccess::WaitingWith(F.Manager, Gate).IncomingParams.CustomTag.IsValid());
	return true;
}

/**
 * A node is acting only while the manager calls it. While the manager has a node do something, the game's record of the node says
 * since when, and everything the node starts from inside that call goes by that moment. Once the call returns the record says so,
 * and what reaches the node afterwards goes by the moment it arrives.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNodeCall_ANodeIsActingOnlyWhileItIsCalled,
	"SimpleQuest.NodeCall.ANodeIsActingOnlyWhileTheManagerCallsIt", QuestStepGateTest::Flags)
bool FQuestNodeCall_ANodeIsActingOnlyWhileItIsCalled::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.FollowByName({ TAG_StepGate_Gated });
	F.Register();
	TestEqual(TEXT("the moment Gated is acting since, before anything activated it"), FAccess::ActingSince(F.Manager, F.Gated), INDEX_NONE);

	int32 WhileStarting = INDEX_NONE;
	F.Listener->Answers.Add(TEXT("Gated Started"), [&]() { WhileStarting = FAccess::ActingSince(F.Manager, F.Gated); });
	if (!F.StartLive(*this, F.Gated)) return false;
	TestNotEqual(TEXT("the moment Gated is acting since, read from inside its STARTED"), WhileStarting, static_cast<int32>(INDEX_NONE));
	TestEqual(TEXT("the moment Gated is acting since, once the call that started it returned"), FAccess::ActingSince(F.Manager, F.Gated), INDEX_NONE);
	return true;
}

/**
 * A Quest that is given starts the entry wired to the outcome that reached it, as one with no giver does. A Quest's Entry node has an
 * output for each outcome that can reach the Quest, and a Quest with a giver waits to be given before it starts anything. The give
 * used to start the Quest with no outcome, so an entry wired to one outcome never started.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_AGivenQuestStartsTheEntryForItsOutcome,
	"SimpleQuest.StepGate.AQuestThatIsGivenStartsTheEntryWiredToTheOutcomeThatReachedIt", QuestStepGateTest::Flags)
bool FQuestStepGate_AGivenQuestStartsTheEntryForItsOutcome::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	for (const bool bDone : { true, false })
	{
		for (const bool bHasGiver : { false, true })
		{
			const FString Case = FString(bDone ? TEXT("Source completes with Done, ") : TEXT("Source completes with its other outcome, "))
				+ (bHasGiver ? TEXT("Chapter has a giver: ") : TEXT("Chapter has no giver: "));
			FChapterFixture F;
			if (!F.Build(*this)) return false;
			const FGameplayTag Outcome = bDone ? TAG_StepGate_Done : TAG_StepGate_Other;   // the fixture's tags exist once it is built
			FAccess::SetAuthoredId(F.Source, FGuid::NewGuid());   // a completion with no authored Step behind it has no identity
			FAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Chapter);
			FAccess::WireOutcome(F.Source, TAG_StepGate_Other, TAG_StepGate_Chapter);
			FAccess::AddEntryFrom(F.Chapter, TAG_StepGate_Source, TAG_StepGate_Done, TAG_StepGate_Inner);
			FAccess::AddEntryFrom(F.Chapter, TAG_StepGate_Source, TAG_StepGate_Other, TAG_StepGate_Deep);
			F.Register();
			if (bHasGiver) F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Chapter));
			if (!F.StartLive(*this, F.Source)) return false;
			UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Source);
			if (!TestNotNull(*(Case + TEXT("the objective Source runs")), Objective)) return false;
			Objective->CompleteNow(Outcome);
			if (bHasGiver)
			{
				if (!TestTrue(*(Case + TEXT("Chapter waits for its giver")), F.IsPendingGiver(TAG_StepGate_Chapter))) return false;
				TestFalse(*(Case + TEXT("a Step in Chapter is Live while Chapter waits for its giver")),
					F.IsLive(TAG_StepGate_Inner) || F.IsLive(TAG_StepGate_Deep));
				F.Give(TAG_StepGate_Chapter);
			}
			if (!TestTrue(*(Case + TEXT("Chapter started")), F.IsStarted(TAG_StepGate_Chapter))) return false;
			TestEqual(*(Case + TEXT("Inner, wired to Chapter's entry for Source's Done, is Live")), F.IsLive(TAG_StepGate_Inner), bDone);
			TestEqual(*(Case + TEXT("Deep, wired to Chapter's entry for Source's other outcome, is Live")), F.IsLive(TAG_StepGate_Deep), !bDone);
			TestTrue(*(Case + TEXT("Chapter's history says which of Source's outcomes it started by")),
				F.QuestState->GetLatestEntry(TAG_StepGate_Chapter).IncomingOutcomeTag == Outcome);
		}
	}
	return true;
}

/**
 * The same, with a save loaded between the offer and the give. The save keeps what an offered Quest was activated with, the outcome
 * included, so the give in the game that loaded it starts the same entry.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_AQuestGivenAfterALoadStartsTheEntryForItsOutcome,
	"SimpleQuest.StepGate.AQuestGivenOnceASaveIsLoadedStartsTheEntryWiredToTheOutcomeThatReachedIt", QuestStepGateTest::Flags)
bool FQuestStepGate_AQuestGivenAfterALoadStartsTheEntryForItsOutcome::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FChapterFixture Saving;
	FChapterFixture Loading;
	if (!Saving.Build(*this) || !Loading.Build(*this)) return false;
	FAccess::SetAuthoredId(Saving.Source, FGuid::NewGuid());   // a completion with no authored Step behind it has no identity
	FAccess::WireOutcome(Saving.Source, TAG_StepGate_Done, TAG_StepGate_Chapter);
	FAccess::AddEntryFrom(Saving.Chapter, TAG_StepGate_Source, TAG_StepGate_Done, TAG_StepGate_Inner);
	Loading.Graph = Saving.Graph;
	Saving.Register();
	Saving.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Chapter));
	if (!Saving.StartLive(*this, Saving.Source) || !Saving.CompleteObjective(*this, Saving.Source)) return false;
	if (!TestTrue(TEXT("Chapter waits for its giver in the game that makes the save"), Saving.IsPendingGiver(TAG_StepGate_Chapter))) return false;

	const FSimpleQuestSaveSnapshot Save = USimpleQuestBlueprintLibrary::CaptureQuestState(Saving.World.GetTestWorld());
	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(Loading.World.GetTestWorld(), Save, false);
	Loading.Restore();
	if (!TestTrue(TEXT("Chapter waits for its giver in the game that loaded the save"), Loading.IsPendingGiver(TAG_StepGate_Chapter))) return false;

	Loading.Give(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Chapter started in the game that loaded the save, once it was given"), Loading.IsStarted(TAG_StepGate_Chapter))) return false;
	TestTrue(TEXT("Inner, wired to Chapter's entry for Source's Done, is Live in the game that loaded the save"), Loading.IsLive(TAG_StepGate_Inner));
	return true;
}

/**
 * A Step that is given has in its history the outcome that reached it, as one with no giver does. The give used to start the Step with
 * no outcome, so its history and its objective were told that no outcome had reached it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_AGivenStepKeepsTheOutcomeThatReachedIt,
	"SimpleQuest.StepGate.AStepThatIsGivenHasInItsHistoryTheOutcomeThatReachedIt", QuestStepGateTest::Flags)
bool FQuestStepGate_AGivenStepKeepsTheOutcomeThatReachedIt::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	for (const bool bHasGiver : { false, true })
	{
		const FString Case = bHasGiver ? TEXT("Gated has a giver: ") : TEXT("Gated has no giver: ");
		FFixture F;
		if (!F.Build(*this)) return false;
		FAccess::SetAuthoredId(F.Source, FGuid::NewGuid());   // a completion with no authored Step behind it has no identity
		FAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Gated);
		F.Register();
		if (bHasGiver) F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Gated));
		if (!F.StartLive(*this, F.Source) || !F.CompleteObjective(*this, F.Source)) return false;
		if (bHasGiver)
		{
			if (!TestTrue(*(Case + TEXT("Gated waits for its giver")), F.IsPendingGiver(TAG_StepGate_Gated))) return false;
			F.Give(TAG_StepGate_Gated);
		}
		if (!TestTrue(*(Case + TEXT("Gated is Live")), F.IsLive(TAG_StepGate_Gated))) return false;
		TestTrue(*(Case + TEXT("Gated's history says Source's Done is the outcome it started by")),
			F.QuestState->GetLatestEntry(TAG_StepGate_Gated).IncomingOutcomeTag == TAG_StepGate_Done);
	}
	return true;
}
/**
 * A Step advertises the rewards each of its outcomes leads to, and the running game and the questline asset give the same answer. For
 * each outcome, and once for any outcome, the compiler lists the Grant Rewards nodes a wire from there reaches. The running game finds
 * those nodes among the ones its manager registered, and the asset query finds them among the asset's own.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_AStepAdvertisesItsRewards,
	"SimpleQuest.StepGate.AStepAdvertisesTheRewardsEachOfItsOutcomesLeadsTo", QuestStepGateTest::Flags)
bool FQuestStepGate_AStepAdvertisesItsRewards::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FSaveFixture F;
	if (!F.BuildUnwired(*this)) return false;
	UQuestStepGateTestRewardNode *OnDone, *OnOther, *OnAny;
	const FName DoneKey  = F.Place(TAG_StepGate_Questline, OnDone);
	const FName OtherKey = F.Place(TAG_StepGate_Questline, OnOther);
	const FName AnyKey   = F.Place(TAG_StepGate_Questline, OnAny);
	FAccess::AddReward(OnDone, F.AddReward({ TAG_StepGate_Coin }));
	FAccess::AddReward(OnOther, F.AddReward({ TAG_StepGate_Gem, TAG_StepGate_Gem }));
	FAccess::AddReward(OnAny, F.AddReward({ TAG_StepGate_Key }));
	FAccess::AdvertiseReward(F.Source, TAG_StepGate_Done.GetTagName(), DoneKey);
	FAccess::AdvertiseReward(F.Source, TAG_StepGate_Other.GetTagName(), OtherKey);
	FAccess::AdvertiseReward(F.Source, NAME_None, AnyKey);
	F.Register();

	// The kinds of reward in a list, in order, by the last part of each kind's tag.
	const auto Kinds = [](const TArray<FQuestRewardPreview>& Previews)
	{
		TArray<FString> Names;
		for (const FQuestRewardPreview& Preview : Previews)
		{
			const FString Name = Preview.RewardType.ToString();
			Names.Add(Name.RightChop(Name.Find(TEXT("."), ESearchCase::CaseSensitive, ESearchDir::FromEnd) + 1));
		}
		return FString::Join(Names, TEXT(", "));
	};
	const auto Under = [&Kinds](const TMap<FGameplayTag, FQuestRewardPreviewList>& ByOutcome, const FGameplayTag Outcome)
	{
		const FQuestRewardPreviewList* List = ByOutcome.Find(Outcome);
		return List ? Kinds(List->Previews) : FString(TEXT("(no entry)"));
	};
	const FGameplayTag AnyOutcome = TAG_Outcome_AnyOutcome.GetTag();
	UWorld* World = F.World.GetTestWorld();

	using FByOutcome = TMap<FGameplayTag, FQuestRewardPreviewList>;
	const FByOutcome FromAsset = USimpleQuestBlueprintLibrary::GetAdvertisedRewardsFromAsset(F.Graph.Get(), TAG_StepGate_Source, nullptr);
	TestEqual(TEXT("the asset: what Source's Done pays"), Under(FromAsset, TAG_StepGate_Done), FString(TEXT("Coin")));
	TestEqual(TEXT("the asset: what Source's other outcome pays"), Under(FromAsset, TAG_StepGate_Other), FString(TEXT("Gem, Gem")));
	TestEqual(TEXT("the asset: what Source pays on any outcome"), Under(FromAsset, AnyOutcome), FString(TEXT("Key")));

	const FByOutcome FromGame = USimpleQuestBlueprintLibrary::GetAdvertisedRewards(World, TAG_StepGate_Source, nullptr);
	TestEqual(TEXT("the running game: what Source's Done pays"), Under(FromGame, TAG_StepGate_Done), FString(TEXT("Coin")));
	TestEqual(TEXT("the running game: what Source's other outcome pays"), Under(FromGame, TAG_StepGate_Other), FString(TEXT("Gem, Gem")));
	TestEqual(TEXT("the running game: what Source pays on any outcome"), Under(FromGame, AnyOutcome), FString(TEXT("Key")));

	const auto ForDone = [&](const bool bAndAny)
	{
		return Kinds(USimpleQuestBlueprintLibrary::GetAdvertisedRewardsForOutcome(World, TAG_StepGate_Source, TAG_StepGate_Done, nullptr, bAndAny));
	};
	TestEqual(TEXT("the running game, asked about Done alone"), ForDone(false), FString(TEXT("Coin")));
	TestEqual(TEXT("the running game, asked about Done and any outcome"), ForDone(true), FString(TEXT("Coin, Key")));

	const FByOutcome WithAny = FAccess::AdvertisedWithAnyOutcome(F.Manager, TAG_StepGate_Source);
	TestEqual(TEXT("the manager's list for Done, with the any-outcome rewards added"), Under(WithAny, TAG_StepGate_Done), FString(TEXT("Coin, Key")));
	TestEqual(TEXT("the manager's list for the other outcome, with the any-outcome rewards added"),
		Under(WithAny, TAG_StepGate_Other), FString(TEXT("Gem, Gem, Key")));
	return true;
}

/**
 * A Step that is running turns another activation away. This asks that the Step keeps what it was started with: its COMPLETED names
 * the actor that started it, and ACTIVATION FAILED names the actor that was turned away. The first pass, with nothing refused, shows
 * COMPLETED does name the actor that started the Step.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_RunningStepKeepsWhatItWasStartedWith,
	"SimpleQuest.StepGate.ARunningStepThatRefusesAnActivationKeepsWhatItWasStartedWith", QuestStepGateTest::Flags)
bool FQuestStepGate_RunningStepKeepsWhatItWasStartedWith::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const bool bRefusedMeanwhile : { false, true })
	{
		const FString Case = bRefusedMeanwhile ? TEXT("a second Activate Quest was refused meanwhile: ") : TEXT("nothing refused: ");
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.ListenToTheOffer();
		AActor* Starter = F.World.GetTestWorld()->SpawnActor<AActor>();
		AActor* Latecomer = F.World.GetTestWorld()->SpawnActor<AActor>();
		FQuestObjectiveActivationParams ByStarter, ByLatecomer;
		ByStarter.Instigator = Starter;
		ByLatecomer.Instigator = Latecomer;

		F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, ByStarter));
		if (!TestTrue(*(Case + TEXT("Gated runs")), F.IsLive(TAG_StepGate_Gated))) return false;
		if (bRefusedMeanwhile)
		{
			F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, ByLatecomer));
			if (!TestEqual(*(Case + TEXT("times the second request was refused because Gated already runs")),
				F.Listener->ActivationFailuresFor(EQuestActivationBlocker::AlreadyLive), 1)) return false;
			TestTrue(*(Case + TEXT("ACTIVATION FAILED names the actor that was turned away as its instigator")),
				F.Listener->ActivationFailureInstigators.Last().Get() == Latecomer);
		}

		if (!F.CompleteObjective(*this, F.Gated)) return false;
		if (!TestEqual(*(Case + TEXT("COMPLETED events for Gated")), F.Listener->Completions.Num(), 1)) return false;
		const AActor* Named = F.Listener->Completions[0].Payload.Instigator.Get();
		TestTrue(*(Case + TEXT("COMPLETED names the actor that started Gated as its instigator")), Named == Starter);
		if (Named != Starter)
		{
			AddInfo(Case + TEXT("it names ") + (Named == Latecomer ? FString(TEXT("the actor whose request was refused")) : GetNameSafe(Named)));
		}
	}
	return true;
}

/**
 * A Step that is offered to a Giver turns another activation away too, and what it waits with is what the give starts it from. This
 * asks that the offer keeps what it came with, and that ACTIVATION FAILED names the actor that was turned away.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_OfferedStepKeepsWhatItWasOfferedWith,
	"SimpleQuest.StepGate.AnOfferedStepThatRefusesAnActivationKeepsWhatItWasOfferedWith", QuestStepGateTest::Flags)
bool FQuestStepGate_OfferedStepKeepsWhatItWasOfferedWith::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	F.ListenToTheOffer();
	AActor* Starter = F.World.GetTestWorld()->SpawnActor<AActor>();
	AActor* Latecomer = F.World.GetTestWorld()->SpawnActor<AActor>();
	FQuestObjectiveActivationParams ByStarter, ByLatecomer;
	ByStarter.Instigator = Starter;
	ByLatecomer.Instigator = Latecomer;

	F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Gated));
	F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, ByStarter));
	if (!TestTrue(TEXT("Gated is offered"), F.IsPendingGiver(TAG_StepGate_Gated))) return false;
	if (!TestTrue(TEXT("before the second request: what Gated waits with names the actor it was offered for"),
		FAccess::Pending(F.Manager, F.Gated).IncomingParams.Instigator.Get() == Starter)) return false;

	F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, ByLatecomer));
	if (!TestEqual(TEXT("times the second request was refused because Gated is already offered"),
		F.Listener->ActivationFailuresFor(EQuestActivationBlocker::AlreadyPendingGiver), 1)) return false;
	TestTrue(TEXT("ACTIVATION FAILED names the actor that was turned away as its instigator"),
		F.Listener->ActivationFailureInstigators.Last().Get() == Latecomer);
	TestTrue(TEXT("what Gated waits with still names the actor it was offered for"),
		FAccess::Pending(F.Manager, F.Gated).IncomingParams.Instigator.Get() == Starter);
	return true;
}

/**
 * An activation clears the Step's Deactivated fact before it starts the Step, and a subscriber to that fact can start the Step first.
 * The activation that was under way is then turned away. This asks that the Step keeps what the subscriber started it with.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_StepStartedDuringAnotherActivationKeepsItsOwn,
	"SimpleQuest.StepGate.AStepStartedWhileAnotherActivationWasUnderWayKeepsWhatItWasStartedWith", QuestStepGateTest::Flags)
bool FQuestStepGate_StepStartedDuringAnotherActivationKeepsItsOwn::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	F.ListenToTheOffer();
	AActor* Slower = F.World.GetTestWorld()->SpawnActor<AActor>();
	AActor* Quicker = F.World.GetTestWorld()->SpawnActor<AActor>();
	FQuestObjectiveActivationParams BySlower, ByQuicker;
	BySlower.Instigator = Slower;
	ByQuicker.Instigator = Quicker;

	// Deactivated first, so the next activation has a fact to clear.
	if (!F.StartLive(*this, F.Gated)) return false;
	F.Deactivate(TAG_StepGate_Gated);
	const FGameplayTag Deactivated = FQuestTagComposer::ResolveStateFactTag(TAG_StepGate_Gated, EQuestStateLeaf::Deactivated);
	if (!TestTrue(TEXT("Gated is deactivated"), F.WorldState->HasFact(Deactivated) && !F.IsLive(TAG_StepGate_Gated))) return false;
	F.Signals->SubscribeMessage<FWorldStateFactRemovedEvent>(Deactivated, F.Listener.Get(), &UQuestStepGateTestListener::OnFactRemoved,
		FSignalRoutingDefaults::ExactOnly);

	bool bGotInFirst = false;
	F.Listener->WhateverHappens = [&](const FString& What)
	{
		if (bGotInFirst || !What.EndsWith(TEXT(" removed"))) return;
		bGotInFirst = true;
		F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, ByQuicker));
	};
	const int32 CompletionsBefore = F.Listener->Completions.Num();
	F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, BySlower));
	F.Listener->WhateverHappens = nullptr;

	// Preconditions. Without them a pass would mean only that nothing got in first.
	if (!TestTrue(TEXT("the second request got in first, and Gated runs"), bGotInFirst && F.IsLive(TAG_StepGate_Gated))) return false;
	if (!TestEqual(TEXT("times the first request was then refused because Gated already runs"),
		F.Listener->ActivationFailuresFor(EQuestActivationBlocker::AlreadyLive), 1)) return false;
	TestTrue(TEXT("ACTIVATION FAILED names the actor that was turned away as its instigator"),
		F.Listener->ActivationFailureInstigators.Last().Get() == Slower);

	if (!F.CompleteObjective(*this, F.Gated)) return false;
	if (!TestEqual(TEXT("COMPLETED events for Gated"), F.Listener->Completions.Num() - CompletionsBefore, 1)) return false;
	TestTrue(TEXT("COMPLETED names the actor that started Gated as its instigator"),
		F.Listener->Completions.Last().Payload.Instigator.Get() == Quicker);
	return true;
}

/**
 * A subscriber to ACTIVATION FAILED can end the Step that refused and have it offered again, all before the refusal is finished. What
 * the Step waits with then came with the new offer. This asks that finishing the refusal leaves it there.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_StepOfferedAgainFromInsideItsRefusal,
	"SimpleQuest.StepGate.AStepOfferedAgainFromInsideItsRefusalKeepsWhatThatOfferCameWith", QuestStepGateTest::Flags)
bool FQuestStepGate_StepOfferedAgainFromInsideItsRefusal::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	F.ListenToTheOffer();
	AActor* Starter = F.World.GetTestWorld()->SpawnActor<AActor>();
	AActor* Latecomer = F.World.GetTestWorld()->SpawnActor<AActor>();
	AActor* Third = F.World.GetTestWorld()->SpawnActor<AActor>();
	FQuestObjectiveActivationParams ByStarter, ByLatecomer, ByThird;
	ByStarter.Instigator = Starter;
	ByLatecomer.Instigator = Latecomer;
	ByThird.Instigator = Third;

	F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, ByStarter));
	if (!TestTrue(TEXT("Gated runs"), F.IsLive(TAG_StepGate_Gated))) return false;

	bool bAnswered = false;
	F.Listener->AnswerActivationFailed = [&]()
	{
		if (bAnswered) return;
		bAnswered = true;
		F.Deactivate(TAG_StepGate_Gated);
		F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Gated));
		F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, ByThird));
	};
	F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(TAG_StepGate_Gated, ByLatecomer));
	F.Listener->AnswerActivationFailed = nullptr;

	// Preconditions. Without them a pass would mean only that the refusal was never answered, or that Gated was not offered again.
	if (!TestTrue(TEXT("the refusal was answered"), bAnswered)) return false;
	if (!TestTrue(TEXT("Gated is offered again"), F.IsPendingGiver(TAG_StepGate_Gated) && !F.IsLive(TAG_StepGate_Gated))) return false;

	TestTrue(TEXT("what Gated waits with names the actor the new offer was for"),
		FAccess::Pending(F.Manager, F.Gated).IncomingParams.Instigator.Get() == Third);
	return true;
}

/**
 * Only a Step keeps its own. A Quest that is offered can be reached again by another wire, and it is offered again: what it waits with
 * is what the latest arrival came with.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_OfferedQuestReachedAgain,
	"SimpleQuest.StepGate.AnOfferedQuestThatIsReachedAgainWaitsWithWhatTheLatestArrivalCameWith", QuestStepGateTest::Flags)
bool FQuestStepGate_OfferedQuestReachedAgain::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FChapterFixture F;
	if (!F.Build(*this)) return false;
	FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
	FAccess::WireOutcome(F.Source, TAG_StepGate_Done, TAG_StepGate_Chapter);
	FAccess::WireOutcome(F.Gated, TAG_StepGate_Done, TAG_StepGate_Chapter);
	F.Register();
	F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Chapter));
	if (!F.StartLive(*this, F.Source) || !F.StartLive(*this, F.Gated)) return false;

	if (!F.CompleteObjective(*this, F.Source)) return false;
	if (!TestTrue(TEXT("Chapter is offered"), F.IsPendingGiver(TAG_StepGate_Chapter))) return false;
	if (!TestTrue(TEXT("before the second arrival: what Chapter waits with came from Source"),
		FAccess::Pending(F.Manager, F.Chapter).IncomingParams.OriginTag == TAG_StepGate_Source)) return false;

	if (!F.CompleteObjective(*this, F.Gated)) return false;
	if (!TestTrue(TEXT("Chapter is still offered"), F.IsPendingGiver(TAG_StepGate_Chapter))) return false;
	TestTrue(TEXT("what Chapter waits with came from Gated"),
		FAccess::Pending(F.Manager, F.Chapter).IncomingParams.OriginTag == TAG_StepGate_Gated);
	return true;
}

/**
 * A Quest whose start has finished is told apart from one that is still starting. With nothing running inside it, as when the one Step
 * it started has been deactivated, the Quest does not read as running, and activating it again publishes ACTIVATED and STARTED again.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_QuestWithNothingRunningActivatedAgain,
	"SimpleQuest.StepGate.AQuestWithNothingRunningInsideIsAnnouncedAgainWhenItIsActivatedAgain", QuestStepGateTest::Flags)
bool FQuestStepGate_QuestWithNothingRunningActivatedAgain::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FChapterFixture F;
	if (!F.Build(*this)) return false;
	FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
	F.Register();
	F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner });

	F.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Inner runs"), F.IsLive(TAG_StepGate_Inner))) return false;
	F.Deactivate(TAG_StepGate_Inner);
	if (!TestTrue(TEXT("Chapter has nothing running inside it"), !F.IsLive(TAG_StepGate_Inner) && !F.IsLive(TAG_StepGate_Chapter))) return false;
	if (!TestEqual(TEXT("STARTED events for the Quest after the first activation"), F.Listener->Count(TEXT("Chapter Started")), 1)) return false;

	F.RequestActivation(TAG_StepGate_Chapter);
	TestTrue(TEXT("Inner runs again"), F.IsLive(TAG_StepGate_Inner));
	TestEqual(TEXT("ACTIVATED events for the Quest"), F.Listener->Count(TEXT("Chapter Activated")), 2);
	TestEqual(TEXT("STARTED events for the Quest"), F.Listener->Count(TEXT("Chapter Started")), 2);
	AddInfo(FString(TEXT("what was heard: ")) + F.Listener->SequenceText());
	return true;
}

/**
 * A Quest is Live only once something inside it is, so during its own start it does not read as running yet. A subscriber to its
 * ACTIVATED or STARTED that activates it again reaches it then. That is one more way into the run that is starting, so this asks for
 * one ACTIVATED and one STARTED, one start of the Step inside, and both arrivals in the Quest's history. Activation flows in: the Quest's
 * STARTED goes out before the Step inside starts, wherever the second activation was asked for. The last pass asks from inside the
 * Step's own STARTED, which is after the Quest has started what is inside it, and shows that arrival is announced as well.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_QuestActivatedAgainDuringItsOwnStart,
	"SimpleQuest.StepGate.AQuestActivatedAgainFromInsideItsOwnStartIsAnnouncedOnce", QuestStepGateTest::Flags)
bool FQuestStepGate_QuestActivatedAgainDuringItsOwnStart::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	for (const TCHAR* During : { TEXT("Chapter Activated"), TEXT("Chapter Started"), TEXT("Inner Started") })
	{
		const FString Case = FString::Printf(TEXT("Activate Quest from inside %s: "), During);
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner });
		bool bAsked = false;
		F.Listener->Answers.Add(During, [&]()
		{
			bAsked = true;
			F.RequestActivation(TAG_StepGate_Chapter);
		});
		F.RequestActivation(TAG_StepGate_Chapter);

		// Preconditions. Without them a pass would mean only that the Quest was never activated a second time.
		if (!TestTrue(*(Case + TEXT("the second activation was asked for, and Inner runs")), bAsked && F.IsLive(TAG_StepGate_Inner))) return false;

		TestEqual(*(Case + TEXT("ACTIVATED events for the Quest")), F.Listener->Count(TEXT("Chapter Activated")), 1);
		TestEqual(*(Case + TEXT("STARTED events for the Quest")), F.Listener->Count(TEXT("Chapter Started")), 1);
		TestEqual(*(Case + TEXT("STARTED events for Inner")), F.Listener->Count(TEXT("Inner Started")), 1);
		TestEqual(*(Case + TEXT("starts in Inner's history")), F.StartsOf(TAG_StepGate_Inner), 1);
		TestNotNull(*(Case + TEXT("Inner's objective")), F.ObjectiveOf(F.Inner));
		TestEqual(*(Case + TEXT("arrivals in the Quest's history, one for each activation")), F.StartsOf(TAG_StepGate_Chapter), 2);
		TestEqual(*(Case + TEXT("ENTRY RECORDED events for the Quest, one for each activation")), F.AnnouncedStartsOf(TAG_StepGate_Chapter), 2);
		TestEqual(*(Case + TEXT("what was heard, in order")), F.Listener->SequenceText(),
			FString(TEXT("Chapter Activated, Chapter Started, Inner Activated, Inner Started")));
	}
	return true;
}

/**
 * A Trigger component decides which Steps a fire goes to before it publishes anything, so a Step that starts during the fire waits for
 * the next one. This asks the same of a Step that was running when the fire happened and whose run was replaced while the fire was
 * being delivered to another Step: by being stopped and started, and by finishing and starting again. The first pass, with nothing
 * replaced, shows the fire does reach Source.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_FireReachesOnlyTheRunItWasFiredAt,
	"SimpleQuest.StepGate.ATriggerFireReachesOnlyTheRunItWasFiredAt", QuestStepGateTest::Flags)
bool FQuestStepGate_FireReachesOnlyTheRunItWasFiredAt::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	enum class EDuringTheFire { Nothing, StoppedAndStarted, FinishedAndStarted };
	for (const EDuringTheFire During : { EDuringTheFire::Nothing, EDuringTheFire::StoppedAndStarted, EDuringTheFire::FinishedAndStarted })
	{
		const FString Case = During == EDuringTheFire::Nothing ? TEXT("nothing replaced: ")
			: During == EDuringTheFire::StoppedAndStarted ? TEXT("Source stopped and started while the fire reaches Gated: ")
			: TEXT("Source finished and started again while the fire reaches Gated: ");
		FFixture F;
		if (!F.Build(*this)) return false;
		if (During == EDuringTheFire::FinishedAndStarted) FAccess::SetResettable(F.Source, true);
		UQuestStepGateTestCounter* Counter = F.StartCounter(*this, 3);   // registers the questline and starts Gated
		if (!Counter || !F.StartLive(*this, F.Source)) return false;
		F.ListenToProgress();

		UQuestStepGateTestObjective* First = F.ObjectiveOf(F.Source);
		if (!TestNotNull(*(Case + TEXT("Source's objective before the fire")), First)) return false;
		int32 FirstHadReceived = INDEX_NONE;
		bool bReplaced = false;
		F.Listener->AnswerProgress = [&]()
		{
			if (During == EDuringTheFire::Nothing || bReplaced) return;
			bReplaced = true;
			FirstHadReceived = First->FiresReceived;
			if (During == EDuringTheFire::StoppedAndStarted) F.Deactivate(TAG_StepGate_Source);
			else First->CompleteNow(TAG_StepGate_Done);
			F.RequestActivation(TAG_StepGate_Source);
		};

		AActor* Owner = F.World.GetTestWorld()->SpawnActor<AActor>();
		UQuestTriggerComponent* Trigger = NewObject<UQuestTriggerComponent>(Owner);
		Trigger->AddTagsToTrigger(FGameplayTagContainer::CreateFromArray(TArray<FGameplayTag>{ TAG_StepGate_Gated, TAG_StepGate_Source }));
		Trigger->RegisterComponent();
		Owner->DispatchBeginPlay();
		Trigger->SendTriggerEvent();

		TestEqual(*(Case + TEXT("units Gated counted from the fire")), Counter->GetCurrentElements(), 1);
		if (During == EDuringTheFire::Nothing)
		{
			TestEqual(*(Case + TEXT("fires that reached Source's objective")), First->FiresReceived, 1);
			continue;
		}

		// Preconditions. Without them a pass would mean only that the fire got to Source first, or that Source never started again.
		UQuestStepGateTestObjective* Second = F.ObjectiveOf(F.Source);
		if (!TestTrue(*(Case + TEXT("Source's run was replaced before the fire reached Source")), bReplaced && FirstHadReceived == 0)) return false;
		if (!TestTrue(*(Case + TEXT("Source runs a second objective")), Second && Second != First && F.IsLive(TAG_StepGate_Source))) return false;

		TestEqual(*(Case + TEXT("fires that reached the objective of the run that was replaced")), First->FiresReceived, 0);
		TestEqual(*(Case + TEXT("fires that reached the objective of the run that began during the fire")), Second->FiresReceived, 0);
		const int32 Before = Second->FiresReceived;
		Trigger->SendTriggerEvent();
		TestEqual(*(Case + TEXT("fires the next one added to it")), Second->FiresReceived - Before, 1);
	}
	return true;
}

/**
 * The same, for a Step that has a second tag, as everything a Linked Questline places does. A fire that is not sent to a Step is not
 * sent on that Step's second tag either, unless the tag also names a Step the fire is sent to. And when the Trigger component watches
 * a tag that two running Steps share, the fire reaches both, and a run of one that begins while it reaches the other does not get it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_FireOnASharedTagReachesOnlyTheRunsItWasFiredAt,
	"SimpleQuest.StepGate.ATriggerFireOnATagTwoStepsShareReachesOnlyTheRunsItWasFiredAt", QuestStepGateTest::Flags)
bool FQuestStepGate_FireOnASharedTagReachesOnlyTheRunsItWasFiredAt::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	struct FCase
	{
		const TCHAR* Name;
		bool bGatedSharesTheTag;      // off: only Source has the second tag
		bool bWatchesGatedToo;        // the Trigger component watches Gated by its own tag, ahead of the other tag it watches
		bool bSourceRunsAtTheFire;
		bool bSourceStartsDuringIt;   // Source is stopped if it runs, then started, while the fire reaches Gated
		int32 UnitsGatedCounts;
		int32 FiresHeardOnTheSecondTag;   // by the fire, and by the next one as well
	};
	const FCase Cases[] = {
		{ TEXT("both Steps run, the shared tag is watched: "), true, false, true, false, 1, 1 },
		{ TEXT("Source is stopped and started while the fire reaches Gated: "), true, false, true, true, 1, 1 },
		{ TEXT("Source first starts while the fire reaches Gated: "), true, false, false, true, 1, 1 },
		{ TEXT("Source is replaced before the shared tag's turn: "), true, true, true, true, 2, 2 },
		{ TEXT("only Source has the second tag, and nothing is replaced: "), false, true, true, false, 1, 1 },
		{ TEXT("only Source has the second tag, and Source is replaced: "), false, true, true, true, 1, 0 },
	};
	for (const FCase& Each : Cases)
	{
		const FString Case = Each.Name;
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FAccess::ShareTag(F.Graph.Get(), TAG_StepGate_Source, TAG_StepGate_Linked);
		if (Each.bGatedSharesTheTag) FAccess::ShareTag(F.Graph.Get(), TAG_StepGate_Gated, TAG_StepGate_Linked);
		UQuestStepGateTestCounter* Counter = F.StartCounter(*this, 9);   // registers the questline and starts Gated
		if (!Counter) return false;
		if (Each.bSourceRunsAtTheFire && !F.StartLive(*this, F.Source)) return false;
		F.ListenToProgress();
		F.Signals->SubscribeMessage<FQuestTriggerFiredEvent>(TAG_StepGate_Linked, F.Listener.Get(), &UQuestStepGateTestListener::OnTriggerFired);

		UQuestStepGateTestObjective* First = F.ObjectiveOf(F.Source);
		if (!TestEqual(*(Case + TEXT("Source has an objective before the fire")), First != nullptr, Each.bSourceRunsAtTheFire)) return false;
		bool bStarted = false;
		F.Listener->AnswerProgress = [&]()
		{
			if (!Each.bSourceStartsDuringIt || bStarted) return;
			bStarted = true;
			if (Each.bSourceRunsAtTheFire) F.Deactivate(TAG_StepGate_Source);
			F.RequestActivation(TAG_StepGate_Source);
		};

		AActor* Owner = F.World.GetTestWorld()->SpawnActor<AActor>();
		UQuestTriggerComponent* Trigger = NewObject<UQuestTriggerComponent>(Owner);
		TArray<FGameplayTag> Watched;
		if (Each.bWatchesGatedToo) Watched.Add(TAG_StepGate_Gated);
		Watched.Add(Each.bGatedSharesTheTag ? TAG_StepGate_Linked : TAG_StepGate_Source);
		Trigger->AddTagsToTrigger(FGameplayTagContainer::CreateFromArray(Watched));
		Trigger->RegisterComponent();
		Owner->DispatchBeginPlay();
		Trigger->SendTriggerEvent();

		TestEqual(*(Case + TEXT("units Gated counted from the fire")), Counter->GetCurrentElements(), Each.UnitsGatedCounts);
		TestEqual(*(Case + TEXT("fires heard on the second tag")), F.Listener->TriggerFiresHeard, Each.FiresHeardOnTheSecondTag);
		if (!Each.bSourceStartsDuringIt)
		{
			TestEqual(*(Case + TEXT("fires that reached Source's objective")), First->FiresReceived, 1);
			continue;
		}

		// Preconditions. Without them a pass would mean only that Source never started during the fire.
		UQuestStepGateTestObjective* Latest = F.ObjectiveOf(F.Source);
		if (!TestTrue(*(Case + TEXT("Source started during the fire")), bStarted && Latest && Latest != First && F.IsLive(TAG_StepGate_Source)))
		{
			return false;
		}
		TestEqual(*(Case + TEXT("fires that reached the objective of the run that began during the fire")), Latest->FiresReceived, 0);
		const int32 ObjectiveHad = Latest->FiresReceived;
		const int32 TagHad = F.Listener->TriggerFiresHeard;
		Trigger->SendTriggerEvent();
		TestEqual(*(Case + TEXT("fires the next one added to it")), Latest->FiresReceived - ObjectiveHad, 1);
		TestEqual(*(Case + TEXT("fires the next one added on the second tag")), F.Listener->TriggerFiresHeard - TagHad,
			FMath::Max(Each.FiresHeardOnTheSecondTag, 1));
	}
	return true;
}

/**
 * A custom tag that comes with a request is on the events the request produces: a Step's ACTIVATED and STARTED, an offered Step's
 * ACTIVATED and ENABLED, DEACTIVATED, a questline's own start, and the refusal that answers a request for something that can't start.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ACallersCustomTagReachesItsEvents,
	"SimpleQuest.StepGate.ACallersCustomTagReachesTheEventsItsRequestProduces", QuestStepGateTest::Flags)
bool FQuestStepGate_ACallersCustomTagReachesItsEvents::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	const auto With = [](const FGameplayTag CustomTag)
	{
		FQuestObjectiveActivationParams Params;
		Params.CustomTag = CustomTag;
		return Params;
	};
	const auto Follow = [](FFixture& F, const FGameplayTag Quest)
	{
		UQuestStepGateTestListener* Hears = F.Listener.Get();
		const ESignalRoutingMode Alone = FSignalRoutingDefaults::ExactOnly;
		F.Signals->SubscribeMessage<FQuestActivatedEvent>(Quest, Hears, &UQuestStepGateTestListener::OnTaggedActivated, Alone);
		F.Signals->SubscribeMessage<FQuestEnabledEvent>(Quest, Hears, &UQuestStepGateTestListener::OnTaggedEnabled, Alone);
		F.Signals->SubscribeMessage<FQuestStartedEvent>(Quest, Hears, &UQuestStepGateTestListener::OnTaggedStarted, Alone);
		F.Signals->SubscribeMessage<FQuestDeactivatedEvent>(Quest, Hears, &UQuestStepGateTestListener::OnTaggedDeactivated, Alone);
		F.Signals->SubscribeMessage<FQuestActivationFailedEvent>(Quest, Hears, &UQuestStepGateTestListener::OnTaggedActivationFailed, Alone);
	};
	const auto Request = [&With](FFixture& F, const FGameplayTag Quest, const FGameplayTag CustomTag)
	{
		F.Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(Quest, With(CustomTag)));
	};
	const auto Heard = [](const FFixture& F) { return FString::Join(F.Listener->TaggedEvents, TEXT(", ")); };

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		Follow(F, TAG_StepGate_Gated);
		F.Register();
		Request(F, TAG_StepGate_Gated, TAG_StepGate_Other);
		TestEqual(TEXT("a Step started with only a custom tag: its events, each with the tag it carried"), Heard(F),
			FString(TEXT("Activated Other, Started Other")));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		Follow(F, TAG_StepGate_Gated);
		F.Register();
		F.Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(TAG_StepGate_Gated));
		Request(F, TAG_StepGate_Gated, TAG_StepGate_Other);
		if (!TestTrue(TEXT("the Step is on offer"), F.IsPendingGiver(TAG_StepGate_Gated))) return false;
		TestEqual(TEXT("a Step offered with only a custom tag: its events, each with the tag it carried"), Heard(F),
			FString(TEXT("Activated Other, Enabled Other")));
	}
	for (const bool bCallerHasItsOwn : { false, true })
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		Follow(F, TAG_StepGate_Gated);
		F.Register();
		Request(F, TAG_StepGate_Gated, TAG_StepGate_Done);
		if (!TestTrue(TEXT("the Step runs before it is deactivated"), F.IsLive(TAG_StepGate_Gated))) return false;
		F.Listener->TaggedEvents.Reset();

		FQuestEventPayload Callers;
		if (bCallerHasItsOwn) Callers.CustomTag = TAG_StepGate_Other;
		F.Signals->PublishMessage(Tag_Channel_QuestDeactivateRequest,
			FQuestDeactivateRequestEvent(TAG_StepGate_Gated, EDeactivationSource::External, Callers));
		TestEqual(bCallerHasItsOwn ? TEXT("deactivated by a caller with a custom tag of its own: DEACTIVATED carries the caller's")
			: TEXT("deactivated by a caller with no custom tag: DEACTIVATED carries the one the Step was started with"), Heard(F),
			FString(bCallerHasItsOwn ? TEXT("Deactivated Other") : TEXT("Deactivated Done")));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		Follow(F, TAG_StepGate_Questline);
		FAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		FAccess::StartQuestline(F.Manager, F.Graph.Get(), With(TAG_StepGate_Other));
		if (!TestTrue(TEXT("the questline started what it leads to"), F.IsLive(TAG_StepGate_Gated))) return false;
		TestEqual(TEXT("a questline started with only a custom tag: its own events, each with the tag it carried"), Heard(F),
			FString(TEXT("Activated Other, Started Other")));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		Follow(F, TAG_StepGate_Questline);
		FAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		F.Block(TAG_StepGate_Questline);
		FAccess::StartQuestline(F.Manager, F.Graph.Get(), With(TAG_StepGate_Other));
		TestEqual(TEXT("a Blocked questline refuses a start that came with a custom tag: the refusal, with the tag it carried"), Heard(F),
			FString(TEXT("ActivationFailed Other")));
	}
	{
		// Nothing is registered, so the tag names a quest this game has not loaded.
		FFixture F;
		if (!F.Build(*this)) return false;
		Follow(F, TAG_StepGate_Gated);
		AddExpectedMessagePlain(TEXT("no placements reached an activation"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		Request(F, TAG_StepGate_Gated, TAG_StepGate_Other);
		TestEqual(TEXT("a quest that is not loaded refuses a request that came with a custom tag: the refusal, with the tag it carried"),
			Heard(F), FString(TEXT("ActivationFailed Other")));
	}
	return true;
}

/**
 * Block Quest, Clear Block, Deactivate Quest, and Resolve Quest act on one placement. Asked by a Step's second tag, each acts on the
 * Step when it is the only one with that tag, and does nothing when two Steps have it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ASecondTagNamesAStepWhenOnlyOneHasIt,
	"SimpleQuest.StepGate.AStepsSecondTagNamesItToACommandWhenNoOtherStepHasTheTag", QuestStepGateTest::Flags)
bool FQuestStepGate_ASecondTagNamesAStepWhenOnlyOneHasIt::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	// Each refusal warns that the tag names two placements.
	AddExpectedMessagePlain(TEXT("address a single placement by its contextual tag"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 5);

	for (const bool bSourceHasItToo : { false, true })
	{
		const FString Case = bSourceHasItToo ? TEXT("two Steps have the tag: ") : TEXT("one Step has the tag: ");
		const bool bActs = !bSourceHasItToo;
		const auto Build = [this, bSourceHasItToo](FChapterFixture& F)
		{
			if (!F.Build(*this)) return false;
			FAccess::ShareTag(F.Graph.Get(), TAG_StepGate_Gated, TAG_StepGate_Linked);
			if (bSourceHasItToo) FAccess::ShareTag(F.Graph.Get(), TAG_StepGate_Source, TAG_StepGate_Linked);
			F.Register();
			return true;
		};
		{
			FChapterFixture F;
			if (!Build(F)) return false;
			F.Block(TAG_StepGate_Linked);
			TestEqual(*(Case + TEXT("Block Quest by the second tag Blocks Gated")), F.IsBlocked(TAG_StepGate_Gated), bActs);
			TestFalse(*(Case + TEXT("Block Quest by the second tag Blocks Source")), F.IsBlocked(TAG_StepGate_Source));
		}
		{
			FChapterFixture F;
			if (!Build(F)) return false;
			F.Block(TAG_StepGate_Gated);
			if (!TestTrue(*(Case + TEXT("Gated is Blocked by its own tag first")), F.IsBlocked(TAG_StepGate_Gated))) return false;
			F.ClearBlock(TAG_StepGate_Linked);
			TestEqual(*(Case + TEXT("Clear Block by the second tag leaves Gated Blocked")), F.IsBlocked(TAG_StepGate_Gated), !bActs);
		}
		{
			FChapterFixture F;
			if (!Build(F) || !F.StartLive(*this, F.Gated)) return false;
			F.Deactivate(TAG_StepGate_Linked);
			TestEqual(*(Case + TEXT("Deactivate Quest by the second tag leaves Gated running")), F.IsLive(TAG_StepGate_Gated), !bActs);
		}
		{
			FChapterFixture F;
			if (!Build(F) || !F.StartLive(*this, F.Gated)) return false;
			F.Resolve(TAG_StepGate_Linked, TAG_StepGate_Done);
			TestEqual(*(Case + TEXT("Resolve Quest by the second tag completes Gated")), F.IsCompleted(TAG_StepGate_Gated), bActs);
		}
	}
	{
		// Gated's own tag is also Source's second tag, so it names two placements, and one of them is Gated itself.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FAccess::ShareTag(F.Graph.Get(), TAG_StepGate_Source, TAG_StepGate_Gated);
		F.Register();
		F.Block(TAG_StepGate_Gated);
		const FString Case = TEXT("a tag that is one Step's own and another Step's second: ");
		TestFalse(*(Case + TEXT("Block Quest by it Blocks the Step whose own tag it is")), F.IsBlocked(TAG_StepGate_Gated));
		TestFalse(*(Case + TEXT("Block Quest by it Blocks the Step that has it as a second tag")), F.IsBlocked(TAG_StepGate_Source));
	}
	return true;
}

/**
 * The refused activations on record are one game's. A load replaces the game, and so do Reset Quest State and a new game, which
 * load an empty save.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_RefusalsOnRecordEndWithTheirGame,
	"SimpleQuest.StepGate.RefusedActivationsOnRecordEndWithTheGameTheyHappenedIn", QuestStepGateTest::Flags)
bool FQuestStepGate_RefusalsOnRecordEndWithTheirGame::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	for (const bool bByALoad : { false, true })
	{
		const FString Case = bByALoad ? TEXT("a load: ") : TEXT("a new game: ");
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FAccess::Prerequisites(F.Chapter).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		const FSimpleQuestSaveSnapshot Before = USimpleQuestBlueprintLibrary::CaptureQuestState(F.World.GetTestWorld());

		F.RequestActivation(TAG_StepGate_Chapter);
		if (!TestEqual(*(Case + TEXT("refused activations of Chapter on record before it")),
			F.QuestState->GetRefusalHistory(TAG_StepGate_Chapter).Num(), 1)) return false;

		if (bByALoad) USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(F.World.GetTestWorld(), Before, false);
		else FAccess::StartANewGame(F.Manager);
		TestEqual(*(Case + TEXT("refused activations of Chapter on record after it")),
			F.QuestState->GetRefusalHistory(TAG_StepGate_Chapter).Num(), 0);
	}
	return true;
}

/**
 * A trigger fired at a Step whose completion is held is refused, and PROGRESS REFUSED says what the completion waits on. The objective
 * has completed, so the fire never reaches it. It used to be dropped with no event, while the Step was still running.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ATriggerFiredAtAHeldStepIsRefused,
	"SimpleQuest.StepGate.ATriggerFiredAtAStepWhoseCompletionIsHeldIsRefusedWithWhatItWaitsOn", QuestStepGateTest::Flags)
bool FQuestStepGate_ATriggerFiredAtAHeldStepIsRefused::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	for (const EPrerequisiteGateMode Mode : { EPrerequisiteGateMode::GatesProgression, EPrerequisiteGateMode::GatesCompletion })
	{
		const FString Case = StaticEnum<EPrerequisiteGateMode>()->GetNameStringByValue(static_cast<int64>(Mode)) + TEXT(", held on an unmet prerequisite: ");
		FFixture F;
		if (!F.Build(*this)) return false;
		FAccess::SetGateMode(F.Gated, Mode);
		FAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		if (!F.StartLive(*this, F.Gated) || !F.CompleteObjective(*this, F.Gated)) return false;
		if (!TestTrue(*(Case + TEXT("the manager holds Gated's completion")), F.IsHolding(TAG_StepGate_Gated))) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
		if (!TestNotNull(*(Case + TEXT("Gated's live test objective")), Objective)) return false;
		const int32 FiresBefore = Objective->FiresReceived;

		F.FireTrigger(TAG_StepGate_Gated);
		TestEqual(*(Case + TEXT("PROGRESS REFUSED events naming an unmet prerequisite")), F.Listener->RefusalsFor(EQuestActivationBlocker::PrereqUnmet), 1);
		TestEqual(*(Case + TEXT("PROGRESS REFUSED events in all")), F.Listener->Count(TEXT("ProgressRefused")), 1);
		TestEqual(*(Case + TEXT("fires that reached the completed objective")), Objective->FiresReceived - FiresBefore, 0);
		TestTrue(*(Case + TEXT("the manager still holds Gated's completion")), F.IsHolding(TAG_StepGate_Gated));

		F.Block(TAG_StepGate_Gated);
		F.FireTrigger(TAG_StepGate_Gated);
		TestEqual(*(Case + TEXT("PROGRESS REFUSED events naming the block, once Gated is Blocked too")), F.Listener->RefusalsFor(EQuestActivationBlocker::Blocked), 1);
		TestEqual(*(Case + TEXT("PROGRESS REFUSED events in all, after the second fire")), F.Listener->Count(TEXT("ProgressRefused")), 2);

		F.ClearBlock(TAG_StepGate_Gated);
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		if (!TestTrue(*(Case + TEXT("Gated completed once its prerequisite held")), F.IsCompleted(TAG_StepGate_Gated))) return false;
		F.FireTrigger(TAG_StepGate_Gated);
		TestEqual(*(Case + TEXT("PROGRESS REFUSED events in all, after a fire at the finished Step")), F.Listener->Count(TEXT("ProgressRefused")), 2);
	}
	{
		const FString Case = TEXT("held because a hold names what its prerequisite reads: ");
		FFixture F;
		if (!F.Build(*this)) return false;
		FAccess::Prerequisites(F.Gated).AddPathLeaf(TAG_StepGate_Source.GetTagName(), TAG_StepGate_Done.GetTagName());
		F.Register();
		if (!F.StartLive(*this, F.Gated) || !F.StartLive(*this, F.Source) || !F.CompleteObjective(*this, F.Gated)) return false;
		const FQuestAdvancementHold Hold = FAccess::Hold(F.Manager, TAG_StepGate_Source);
		if (!F.CompleteObjective(*this, F.Source)) return false;
		if (!TestTrue(*(Case + TEXT("the manager holds Gated's completion while Source is held")), F.IsHolding(TAG_StepGate_Gated))) return false;

		F.FireTrigger(TAG_StepGate_Gated);
		TestEqual(*(Case + TEXT("PROGRESS REFUSED events naming the hold")), F.Listener->RefusalsFor(EQuestActivationBlocker::HeldForAdvancement), 1);
		TestEqual(*(Case + TEXT("PROGRESS REFUSED events in all")), F.Listener->Count(TEXT("ProgressRefused")), 1);
		FAccess::Release(F.Manager, Hold);
	}
	{
		// A completed objective takes no input at any point. Two moments have one on a Step with nothing standing in its way: UNBLOCKED,
		// which goes out before the held completion it releases, and the Step's own COMPLETED.
		const FString Case = TEXT("fired from UNBLOCKED and from the Step's own COMPLETED: ");
		FFixture F;
		if (!F.Build(*this)) return false;
		FAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		if (!F.StartLive(*this, F.Gated) || !F.CompleteObjective(*this, F.Gated)) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
		if (!TestNotNull(*(Case + TEXT("Gated's live test objective")), Objective)) return false;
		F.Block(TAG_StepGate_Gated);
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		if (!TestTrue(*(Case + TEXT("the manager holds Gated's completion while Gated is Blocked")), F.IsHolding(TAG_StepGate_Gated))) return false;
		F.ListenToBlocks({ TAG_StepGate_Gated });
		F.ListenByName({ TAG_StepGate_Gated });
		int32 FiresSent = 0;
		F.Listener->Answers.Add(TEXT("Gated Unblocked"), [&F, &FiresSent]() { ++FiresSent; F.FireTrigger(TAG_StepGate_Gated); });
		F.Listener->Answers.Add(TEXT("Gated Ended"), [&F, &FiresSent]() { ++FiresSent; F.FireTrigger(TAG_StepGate_Gated); });
		const int32 FiresBefore = Objective->FiresReceived;
		const int32 RefusalsBefore = F.Listener->Count(TEXT("ProgressRefused"));

		F.ClearBlock(TAG_StepGate_Gated);
		if (!TestTrue(*(Case + TEXT("Gated completed once the block was cleared")), F.IsCompleted(TAG_StepGate_Gated))) return false;
		TestEqual(*(Case + TEXT("fires the test sent")), FiresSent, 2);
		TestEqual(*(Case + TEXT("fires that reached the completed objective")), Objective->FiresReceived - FiresBefore, 0);
		TestEqual(*(Case + TEXT("PROGRESS REFUSED events for them")), F.Listener->Count(TEXT("ProgressRefused")) - RefusalsBefore, 0);
	}
	{
		// The objective's own cleanup runs once it has completed and before its Step does, with nothing held.
		const FString Case = TEXT("fired from the cleanup of an objective that has just completed: ");
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		if (!F.StartLive(*this, F.Gated)) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
		if (!TestNotNull(*(Case + TEXT("Gated's live test objective")), Objective)) return false;
		int32 FiresSent = 0;
		int32 FiresReceived = 0;
		Objective->WhenCompleted = [&F, &FiresSent, &FiresReceived, Objective]()
		{
			++FiresSent;
			F.FireTrigger(TAG_StepGate_Gated);
			FiresReceived = Objective->FiresReceived;
		};

		if (!F.CompleteObjective(*this, F.Gated)) return false;
		TestEqual(*(Case + TEXT("fires the test sent")), FiresSent, 1);
		TestEqual(*(Case + TEXT("fires that reached the completed objective")), FiresReceived, 0);
		TestEqual(*(Case + TEXT("PROGRESS REFUSED events")), F.Listener->Count(TEXT("ProgressRefused")), 0);
	}
	{
		// A Step that runs with its prerequisite unmet under Gate Completion takes input as before: only a held completion changes that.
		const FString Case = TEXT("running under Gate Completion with its prerequisite unmet, nothing held: ");
		FFixture F;
		if (!F.Build(*this)) return false;
		FAccess::SetGateMode(F.Gated, EPrerequisiteGateMode::GatesCompletion);
		FAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		if (!F.StartLive(*this, F.Gated)) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
		if (!TestNotNull(*(Case + TEXT("Gated's live test objective")), Objective)) return false;

		F.FireTrigger(TAG_StepGate_Gated);
		TestEqual(*(Case + TEXT("fires that reached the objective")), Objective->FiresReceived, 1);
		TestEqual(*(Case + TEXT("PROGRESS REFUSED events")), F.Listener->Count(TEXT("ProgressRefused")), 0);
	}
	return true;
}

/**
 * Deactivate Quest on a Quest that waits on its prerequisites cancels the wait. The Quest started nothing, so nobody hears DEACTIVATED
 * and it is not marked Deactivated. The wait used to stay, and the prerequisite being met later still started the Quest.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_DeactivatingAWaitingQuestCancelsTheWait,
	"SimpleQuest.StepGate.DeactivateQuestOnAQuestWaitingOnItsPrerequisitesCancelsTheWait", QuestStepGateTest::Flags)
bool FQuestStepGate_DeactivatingAWaitingQuestCancelsTheWait::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FChapterFixture F;
	if (!F.Build(*this)) return false;
	FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
	FAccess::Prerequisites(F.Chapter).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner });

	F.RequestActivation(TAG_StepGate_Chapter);
	if (!TestTrue(TEXT("Chapter waits while the door is shut"), F.IsWaiting(F.Chapter))) return false;

	F.Deactivate(TAG_StepGate_Chapter);
	TestFalse(TEXT("Chapter waits after Deactivate Quest"), F.IsWaiting(F.Chapter));
	TestEqual(TEXT("the events subscribers heard for a Quest that never started"), F.Listener->SequenceText(), FString());
	TestFalse(TEXT("Chapter is marked Deactivated"), FQuestLifecycleQuery::IsDeactivated(F.WorldState, TAG_StepGate_Chapter));

	// Chapter starts Inner each time it starts, so Inner's starts count Chapter's.
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("times Chapter has started Inner once the door opens"), F.StartsOf(TAG_StepGate_Inner), 0);

	F.RequestActivation(TAG_StepGate_Chapter);
	TestEqual(TEXT("times Chapter has started Inner once it is activated again"), F.StartsOf(TAG_StepGate_Inner), 1);
	return true;
}

/**
 * Deactivate Quest on a Quest that has started, with nothing running inside it, deactivates the Quest and says so. A Quest's Live
 * follows from the Steps inside it, so this Quest read as not active and the call did nothing.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_DeactivatingAStartedQuestWithNothingRunning,
	"SimpleQuest.StepGate.DeactivateQuestOnAStartedQuestWithNothingRunningInsideDeactivatesIt", QuestStepGateTest::Flags)
bool FQuestStepGate_DeactivatingAStartedQuestWithNothingRunning::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	{
		// Inner leads nowhere, so once it completes Chapter has started, has not finished, and has nothing running.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		F.RequestActivation(TAG_StepGate_Chapter);
		if (!F.CompleteObjective(*this, F.Inner)) return false;
		if (!TestFalse(TEXT("Chapter is Live once the only Step inside it has completed"), F.IsLive(TAG_StepGate_Chapter))) return false;
		if (!TestTrue(TEXT("Chapter has started and not finished"), FAccess::HasUnfinishedRun(F.Manager, TAG_StepGate_Chapter))) return false;
		F.ListenByName({ TAG_StepGate_Chapter });

		F.Deactivate(TAG_StepGate_Chapter);
		TestEqual(TEXT("the events subscribers heard for Chapter"), F.Listener->SequenceText(), FString(TEXT("Chapter Deactivated")));
		TestTrue(TEXT("Chapter is marked Deactivated"), FQuestLifecycleQuery::IsDeactivated(F.WorldState, TAG_StepGate_Chapter));
		TestFalse(TEXT("Chapter still counts as started and not finished"), FAccess::HasUnfinishedRun(F.Manager, TAG_StepGate_Chapter));

		F.Deactivate(TAG_StepGate_Chapter);
		TestEqual(TEXT("the events subscribers heard for Chapter after a second Deactivate Quest"), F.Listener->SequenceText(),
			FString(TEXT("Chapter Deactivated")));
	}
	{
		// The same from inside the Quest's own ACTIVATED, when nothing in it has started yet.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner });
		F.Listener->Answers.Add(TEXT("Chapter Activated"), [&F]() { F.Deactivate(TAG_StepGate_Chapter); });

		F.RequestActivation(TAG_StepGate_Chapter);
		const FString Case = TEXT("deactivated from its own ACTIVATED: ");
		TestEqual(*(Case + TEXT("the events subscribers heard, in order")), F.Listener->SequenceText(),
			FString(TEXT("Chapter Activated, Chapter Deactivated")));
		TestEqual(*(Case + TEXT("times Chapter started Inner")), F.StartsOf(TAG_StepGate_Inner), 0);
		TestTrue(*(Case + TEXT("Chapter is marked Deactivated")), FQuestLifecycleQuery::IsDeactivated(F.WorldState, TAG_StepGate_Chapter));
	}
	return true;
}

/**
 * A grant runs on a copy of the reward that the game owns. The reward on the questline belongs to the asset, so it had no world, and
 * a variable a grant wrote on it was still there for the next grant and for the next game.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_AGrantRunsOnACopyTheGameOwns,
	"SimpleQuest.StepGate.ARewardIsGrantedFromACopyTheGameOwnsThatStartsFromItsAuthoredValues", QuestStepGateTest::Flags)
bool FQuestStepGate_AGrantRunsOnACopyTheGameOwns::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	for (const bool bOnTheQuestline : { false, true })
	{
		const FString Case = bOnTheQuestline ? TEXT("a questline's own reward: ") : TEXT("a reward on a Grant Rewards node: ");
		FFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestReward* Reward = NewObject<UQuestStepGateTestReward>(F.Graph.Get());
		Reward->HandsOut = { TAG_StepGate_Other };
		Reward->OwnCount = 10;   // what its author set
		Reward->SetFlags(RF_Public | RF_Transactional);   // as a reward saved in an asset has
		FAccess::SetAuthoredId(F.Source, FGuid::NewGuid());
		FAccess::SetResettable(F.Source, true);
		if (bOnTheQuestline)
		{
			FAccess::AddQuestlineReward(F.Graph.Get(), TAG_StepGate_Done, Reward);
			FAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Source);
			FAccess::WireQuestlineExit(F.Source, TAG_StepGate_Done, TAG_StepGate_Questline);
		}
		else
		{
			UQuestStepGateTestRewardNode* RewardNode = nullptr;
			FAccess::WireOutcome(F.Source, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Questline, RewardNode));
			FAccess::AddReward(RewardNode, Reward);
			F.Register();
		}
		F.Signals->SubscribeMessage<FQuestRewardGrantedEvent>(TAG_StepGate_Other, F.Listener.Get(), &UQuestStepGateTestListener::OnNamedRewardGranted);

		for (int32 Grant = 1; Grant <= 2; ++Grant)
		{
			const FString Which = Case + (Grant == 1 ? TEXT("first grant: ") : TEXT("second grant: "));
			// The questline's second grant is in a new game, and the Step's is a replay in the same one.
			if (bOnTheQuestline && Grant == 2) FAccess::StartANewGame(F.Manager);
			if (bOnTheQuestline) FAccess::StartQuestline(F.Manager, F.Graph.Get());
			else                 F.RequestActivation(TAG_StepGate_Source);
			if (!F.CompleteObjective(*this, F.Source)) return false;
			if (!TestEqual(*(Which + TEXT("times the reward has been granted")), Reward->TimesGranted(), Grant)) return false;

			const UQuestStepGateTestReward::FSeen Seen = Reward->Seen();
			TestEqual(*(Which + TEXT("REWARD GRANTED events so far")), F.Listener->Count(TEXT("Other Granted")), Grant);
			TestTrue(*(Which + TEXT("the object that granted was owned by the game's quest manager")), Seen.OwnedBy.Get() == F.Manager);
			TestTrue(*(Which + TEXT("the object that granted had a world")), Seen.bHadAWorld);
			TestTrue(*(Which + TEXT("the object that granted was marked as never saved")), EnumHasAnyFlags(Seen.Flags, RF_Transient));
			TestFalse(*(Which + TEXT("the object that granted kept the flags of an object saved in an asset")),
				EnumHasAnyFlags(Seen.Flags, RF_Public | RF_Transactional));
			TestEqual(*(Which + TEXT("its own count after the grant, which its author set to 10")), Seen.OwnCountAfterLastGrant, 11);
			TestEqual(*(Which + TEXT("the count on the reward as authored")), Reward->OwnCount, 10);
		}
		TestNull(*(Case + TEXT("the world of the reward on the questline")), Reward->GetWorld());
	}
	return true;
}

/**
 * Grant Once pays once when the completion names no Instigator. It counts the quest's completions, and it used to find the game that
 * keeps that count only through the Instigator's world. With none it could not count, and it paid every time.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_GrantOncePaysOnceWithNoInstigator,
	"SimpleQuest.StepGate.GrantOncePaysOnceWhenTheCompletionNamesNoInstigator", QuestStepGateTest::Flags)
bool FQuestStepGate_GrantOncePaysOnceWithNoInstigator::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture F;
	if (!F.Build(*this)) return false;
	UQuestStepGateTestReward* Reward = NewObject<UQuestStepGateTestReward>(F.Graph.Get());
	Reward->HandsOut = { TAG_StepGate_Other };
	Reward->AddModifier(NewObject<UGrantOnceModifier>(Reward));
	UQuestStepGateTestRewardNode* RewardNode = nullptr;
	FAccess::SetAuthoredId(F.Source, FGuid::NewGuid());
	FAccess::SetResettable(F.Source, true);
	FAccess::WireOutcome(F.Source, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Questline, RewardNode));
	FAccess::AddReward(RewardNode, Reward);
	F.Register();
	F.Signals->SubscribeMessage<FQuestRewardGrantedEvent>(TAG_StepGate_Other, F.Listener.Get(), &UQuestStepGateTestListener::OnNamedRewardGranted);

	for (int32 Completion = 1; Completion <= 2; ++Completion)
	{
		F.RequestActivation(TAG_StepGate_Source);
		if (!F.CompleteObjective(*this, F.Source)) return false;
		const FString Which = Completion == 1 ? TEXT("first completion: ") : TEXT("second completion: ");
		if (!TestEqual(*(Which + TEXT("times Source has completed")), F.QuestState->GetResolutionCount(TAG_StepGate_Source), Completion)) return false;
		if (!TestEqual(*(Which + TEXT("times the reward was asked to grant")), Reward->TimesGranted(), Completion)) return false;
		TestEqual(*(Which + TEXT("REWARD GRANTED events so far")), F.Listener->Count(TEXT("Other Granted")), 1);
	}
	return true;
}

/** Require Fact reads its game's facts when the completion names no Instigator. It found the game the same way, and paid whatever the fact said. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_RequireFactReadsItsGameWithNoInstigator,
	"SimpleQuest.StepGate.RequireFactReadsItsGamesFactsWhenTheCompletionNamesNoInstigator", QuestStepGateTest::Flags)
bool FQuestStepGate_RequireFactReadsItsGameWithNoInstigator::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	for (const bool bDoorOpen : { false, true })
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestReward* Reward = NewObject<UQuestStepGateTestReward>(F.Graph.Get());
		Reward->HandsOut = { TAG_StepGate_Other };
		URequireFactModifier* Gate = NewObject<URequireFactModifier>(Reward);
		const FStructProperty* FactToRead = FindFProperty<FStructProperty>(URequireFactModifier::StaticClass(), TEXT("RequiredFact"));
		if (!TestNotNull(TEXT("the Required Fact setting on Require Fact"), FactToRead)) return false;
		*FactToRead->ContainerPtrToValuePtr<FGameplayTag>(Gate) = TAG_StepGate_DoorOpen;
		Reward->AddModifier(Gate);
		UQuestStepGateTestRewardNode* RewardNode = nullptr;
		FAccess::SetAuthoredId(F.Source, FGuid::NewGuid());
		FAccess::WireOutcome(F.Source, TAG_StepGate_Done, F.AddUtility(TAG_StepGate_Questline, RewardNode));
		FAccess::AddReward(RewardNode, Reward);
		F.Register();
		F.Signals->SubscribeMessage<FQuestRewardGrantedEvent>(TAG_StepGate_Other, F.Listener.Get(), &UQuestStepGateTestListener::OnNamedRewardGranted);
		if (bDoorOpen) F.WorldState->AddFact(TAG_StepGate_DoorOpen);

		if (!F.StartLive(*this, F.Source) || !F.CompleteObjective(*this, F.Source)) return false;
		const FString Case = bDoorOpen ? TEXT("the fact is there: ") : TEXT("the fact is not there: ");
		if (!TestEqual(*(Case + TEXT("times the reward was asked to grant")), Reward->TimesGranted(), 1)) return false;
		TestEqual(*(Case + TEXT("REWARD GRANTED events")), F.Listener->Count(TEXT("Other Granted")), bDoorOpen ? 1 : 0);
	}
	return true;
}

/**
 * Get Child Quest Tags lists a Quest's children in the order the compiler's walk put them, which is the order every other list of
 * quests uses. It used to sort them by the spelling of their tags.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ChildTagsInAuthoredOrder,
	"SimpleQuest.StepGate.GetChildQuestTagsListsChildrenInAuthoredOrder", QuestStepGateTest::Flags)
bool FQuestStepGate_ChildTagsInAuthoredOrder::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	const auto Names = [](const TArray<FGameplayTag>& Tags)
	{
		return FString::JoinBy(Tags, TEXT(", "), [](const FGameplayTag& Tag) { return Tag.ToString().RightChop(Tag.RequestDirectParent().ToString().Len() + 1); });
	};

	{
		// Positions that run against the alphabet at both levels, so neither list can come out right by spelling.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FAccess::SetOrder(F.Source, 0, 1, 1);
		FAccess::SetOrder(F.Gated, 0, 2, 2);
		FAccess::SetOrder(F.Chapter, 0, 3, 6);
		FAccess::SetOrder(F.Nested, 0, 4, 5);
		FAccess::SetOrder(F.Deep, 0, 5, 5);
		FAccess::SetOrder(F.Inner, 0, 6, 6);
		F.Register();

		TestEqual(TEXT("The questline's children, in authored order"),
			Names(F.QuestState->GetChildQuestTags(TAG_StepGate_Questline)), FString(TEXT("Source, Gated, Chapter")));
		TestEqual(TEXT("Chapter's children, in authored order"), Names(F.QuestState->GetChildQuestTags(TAG_StepGate_Chapter)), FString(TEXT("Nested, Inner")));
	}
	{
		// Order Bias reaches this list through the position, so a child with no position falls behind the ones that have one.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FAccess::SetOrder(F.Source, 0, 2, 2);
		FAccess::SetOrder(F.Gated, 0, 1, 1);
		F.Register();

		TestEqual(TEXT("A child with no authored position comes after the ones that have one"),
			Names(F.QuestState->GetChildQuestTags(TAG_StepGate_Questline)), FString(TEXT("Gated, Source, Chapter")));
		TestEqual(TEXT("Children with no authored position at all are in natural order"),
			Names(F.QuestState->GetChildQuestTags(TAG_StepGate_Chapter)), FString(TEXT("Inner, Nested")));
	}
	return true;
}

/**
 * A Step whose objective class cannot be loaded, or is abstract, starts with no objective and says so in the log as an error. It used to
 * say nothing for a missing class, and to make an object of an abstract one.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_StepWithNoUsableObjectiveClassSaysSo,
	"SimpleQuest.StepGate.AStepWhoseObjectiveClassIsGoneOrAbstractSaysSoWhenItStarts", QuestStepGateTest::Flags)
bool FQuestStepGate_StepWithNoUsableObjectiveClassSaysSo::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	FFixture F;
	if (!F.Build(*this)) return false;
	FAccess::SetObjectiveClassPath(F.Source, TEXT("/Script/SimpleQuest.AnObjectiveClassThatWasDeleted"));
	FAccess::SetObjectiveClass(F.Gated, UQuestStepGateTestAbstractObjective::StaticClass());
	F.Register();

	AddExpectedMessagePlain(TEXT("has started with no objective, because its Objective Class '/Script/SimpleQuest.AnObjectiveClassThatWasDeleted' could not be loaded"),
		ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("QuestStepGateTestAbstractObjective' is abstract"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);

	// The engine's own warning for a class it cannot find. It gives it once for a path, so whether it comes depends on what ran before.
	AddExpectedMessagePlain(TEXT("Failed to find object"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	F.RequestActivation(TAG_StepGate_Source);
	F.RequestActivation(TAG_StepGate_Gated);
	TestTrue(TEXT("The Step whose class is gone is Live"), F.IsLive(TAG_StepGate_Source));
	TestTrue(TEXT("The Step whose class is abstract is Live"), F.IsLive(TAG_StepGate_Gated));
	TestNull(TEXT("The Step whose class is gone has no objective"), FAccess::LiveObjective(F.Manager, F.Source));
	TestNull(TEXT("The Step whose class is abstract has no objective"), FAccess::LiveObjective(F.Manager, F.Gated));
	return true;
}

namespace QuestStepGateTest
{
	/** Chapter holds Inner and Nested, and Nested holds Deep. Starting Chapter starts Inner and Deep. */
	static bool BuildARunningChapter(FAutomationTestBase& Test, FChapterFixture& F, TFunctionRef<void(FChapterFixture&)> WireIt)
	{
		using FAccess = FQuestStepGateTestAccess;
		if (!F.Build(Test)) return false;
		FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FAccess::AddEntry(F.Chapter, TAG_StepGate_Nested);
		FAccess::AddEntry(F.Nested, TAG_StepGate_Deep);
		WireIt(F);
		F.Register();
		F.RequestActivation(TAG_StepGate_Chapter);
		const bool bRunning = Test.TestTrue(TEXT("Inner and Deep are running before the deactivation"), F.IsLive(TAG_StepGate_Inner) && F.IsLive(TAG_StepGate_Deep))
			&& Test.TestTrue(TEXT("Chapter is Live before the deactivation"), F.IsLive(TAG_StepGate_Chapter));
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested, TAG_StepGate_Deep, TAG_StepGate_Gated, TAG_StepGate_Source });
		return bRunning;
	}
}

/**
 * By default a Quest's graph decides what deactivating it ends. The deactivation goes to what the Quest's Deactivated output is wired to,
 * and the Quest is deactivated only if nothing inside it is running after that. It used to be marked Deactivated and announced whatever
 * was still running inside, which left it Live and Deactivated at once.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_AQuestsGraphDecidesWhatDeactivatingItEnds,
	"SimpleQuest.StepGate.AQuestIsNotDeactivatedWhileSomethingInsideItIsStillRunning", QuestStepGateTest::Flags)
bool FQuestStepGate_AQuestsGraphDecidesWhatDeactivatingItEnds::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	{
		// Nothing is wired, so nothing inside stops.
		FChapterFixture F;
		if (!BuildARunningChapter(*this, F, [](FChapterFixture&) {})) return false;
		F.Deactivate(TAG_StepGate_Chapter);

		TestEqual(TEXT("Nothing wired: what anybody heard"), F.Listener->SequenceText(), FString());
		TestTrue(TEXT("Nothing wired: Inner and Deep are still running"), F.IsLive(TAG_StepGate_Inner) && F.IsLive(TAG_StepGate_Deep));
		TestTrue(TEXT("Nothing wired: Chapter is still Live"), F.IsLive(TAG_StepGate_Chapter));
		TestFalse(TEXT("Nothing wired: Chapter has the Deactivated fact"), FQuestLifecycleQuery::IsDeactivated(F.WorldState, TAG_StepGate_Chapter));
		TestTrue(TEXT("Nothing wired: Chapter's run is still unfinished"), FAccess::HasUnfinishedRun(F.Manager, TAG_StepGate_Chapter));
		TestNotNull(TEXT("Nothing wired: Inner still has its objective"), F.LiveObjective(F.Inner));
	}
	{
		// The Deactivated output stops one of the two Steps, and starts Gated. The other Step keeps Chapter running, and Gated still starts.
		FChapterFixture F;
		if (!BuildARunningChapter(*this, F, [](FChapterFixture& F)
		{
			FAccess::WireDeactivatedToDeactivate(F.Chapter, TAG_StepGate_Inner);
			FAccess::WireDeactivated(F.Chapter, TAG_StepGate_Gated);
		})) return false;
		F.Deactivate(TAG_StepGate_Chapter);

		TestEqual(TEXT("One of two stopped: what anybody heard"), F.Listener->SequenceText(), FString(TEXT("Inner Deactivated, Gated Activated, Gated Started")));
		TestTrue(TEXT("One of two stopped: Deep is still running"), F.IsLive(TAG_StepGate_Deep));
		TestTrue(TEXT("One of two stopped: Chapter is still Live"), F.IsLive(TAG_StepGate_Chapter));
		TestFalse(TEXT("One of two stopped: Chapter has the Deactivated fact"), FQuestLifecycleQuery::IsDeactivated(F.WorldState, TAG_StepGate_Chapter));
	}
	{
		// The Deactivated output stops both Steps. Chapter hears its Steps end first, then is deactivated itself, then starts Gated.
		FChapterFixture F;
		if (!BuildARunningChapter(*this, F, [](FChapterFixture& F)
		{
			FAccess::WireDeactivatedToDeactivate(F.Chapter, TAG_StepGate_Inner);
			FAccess::WireDeactivatedToDeactivate(F.Chapter, TAG_StepGate_Deep);
			FAccess::WireDeactivated(F.Chapter, TAG_StepGate_Gated);
		})) return false;
		F.Deactivate(TAG_StepGate_Chapter);

		TestEqual(TEXT("Both stopped: what anybody heard"), F.Listener->SequenceText(),
			FString(TEXT("Inner Deactivated, Deep Deactivated, Chapter Deactivated, Gated Activated, Gated Started")));
		TestFalse(TEXT("Both stopped: Chapter is Live"), F.IsLive(TAG_StepGate_Chapter));
		TestTrue(TEXT("Both stopped: Chapter has the Deactivated fact"), FQuestLifecycleQuery::IsDeactivated(F.WorldState, TAG_StepGate_Chapter));
		TestFalse(TEXT("Both stopped: Chapter's run is still unfinished"), FAccess::HasUnfinishedRun(F.Manager, TAG_StepGate_Chapter));
	}
	{
		// The Deactivated output stops Inner and starts Deep, which is inside the same Quest. Chapter is deactivated, and then runs again.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		FAccess::WireDeactivatedToDeactivate(F.Chapter, TAG_StepGate_Inner);
		FAccess::WireDeactivated(F.Chapter, TAG_StepGate_Deep);
		F.Register();
		F.RequestActivation(TAG_StepGate_Chapter);
		F.FollowByName({ TAG_StepGate_Chapter, TAG_StepGate_Inner, TAG_StepGate_Nested, TAG_StepGate_Deep });
		F.Deactivate(TAG_StepGate_Chapter);

		TestEqual(TEXT("Starts a Step inside: what anybody heard"), F.Listener->SequenceText(),
			FString(TEXT("Inner Deactivated, Chapter Deactivated, Deep Activated, Deep Started")));
		TestTrue(TEXT("Starts a Step inside: Deep is running, and Chapter is Live with it"), F.IsLive(TAG_StepGate_Deep) && F.IsLive(TAG_StepGate_Chapter));
		TestFalse(TEXT("Starts a Step inside: Chapter is Live and still has the Deactivated fact"),
			F.IsLive(TAG_StepGate_Chapter) && FQuestLifecycleQuery::IsDeactivated(F.WorldState, TAG_StepGate_Chapter));
	}
	{
		// The same for a questline started on its own, whose Start node stops Gated and starts Source.
		FFixture F;
		if (!F.Build(*this)) return false;
		FAccess::AddEntry(F.Graph.Get(), TAG_StepGate_Gated);
		FAccess::WireEntryDeactivatedToDeactivate(F.Graph.Get(), TAG_StepGate_Gated);
		FAccess::WireEntryDeactivated(F.Graph.Get(), TAG_StepGate_Source);
		FAccess::StartQuestline(F.Manager, F.Graph.Get());
		F.FollowByName({ TAG_StepGate_Questline, TAG_StepGate_Gated, TAG_StepGate_Source });
		F.Deactivate(TAG_StepGate_Questline);

		TestEqual(TEXT("A questline that starts a Step of its own: what anybody heard"), F.Listener->SequenceText(),
			FString(TEXT("Gated Deactivated, StepGateFixture Deactivated, Source Activated, Source Started")));
		TestTrue(TEXT("A questline that starts a Step of its own: the questline is Live again"), F.IsLive(TAG_StepGate_Questline));
		TestFalse(TEXT("A questline that starts a Step of its own: the questline still has the Deactivated fact"),
			FQuestLifecycleQuery::IsDeactivated(F.WorldState, TAG_StepGate_Questline));
	}
	{
		// A wire into the Quest's Deactivate input is the default too: here Source's Deactivated output leads to Chapter's Deactivate input.
		FChapterFixture F;
		if (!BuildARunningChapter(*this, F, [](FChapterFixture& F) { FAccess::WireDeactivatedToDeactivate(F.Source, TAG_StepGate_Chapter); })) return false;
		if (!F.StartLive(*this, F.Source)) return false;
		F.Listener->Sequence.Reset();
		F.Deactivate(TAG_StepGate_Source);

		TestEqual(TEXT("By a wire: what anybody heard"), F.Listener->SequenceText(), FString(TEXT("Source Deactivated")));
		TestTrue(TEXT("By a wire: Chapter is still Live"), F.IsLive(TAG_StepGate_Chapter));
		TestFalse(TEXT("By a wire: Chapter has the Deactivated fact"), FQuestLifecycleQuery::IsDeactivated(F.WorldState, TAG_StepGate_Chapter));
	}
	return true;
}

/**
 * Deactivate Inner Graphs is the caller's way past the graph. Everything inside the Quest is ended, then the Quest is deactivated, and
 * nothing wired to a Deactivated output happens for any of them.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_DeactivateInnerGraphsEndsEverythingInside,
	"SimpleQuest.StepGate.DeactivateInnerGraphsEndsEverythingInsideAQuestAndFollowsNoDeactivatedOutput", QuestStepGateTest::Flags)
bool FQuestStepGate_DeactivateInnerGraphsEndsEverythingInside::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	// Every Deactivated output in Chapter leads somewhere, so following any of them shows.
	const auto WireEveryOutput = [](FChapterFixture& F)
	{
		FAccess::WireDeactivated(F.Chapter, TAG_StepGate_Gated);
		FAccess::WireDeactivated(F.Inner, TAG_StepGate_Source);
		FAccess::WireDeactivatedToDeactivate(F.Chapter, TAG_StepGate_Gated);
	};
	const auto CheckItEnded = [this](FChapterFixture& F, const TCHAR* Case)
	{
		const FString Heard = F.Listener->SequenceText();
		TestTrue(*FString::Printf(TEXT("%s: Inner, Deep, and Nested were each heard to deactivate (heard: %s)"), Case, *Heard),
			Heard.Contains(TEXT("Inner Deactivated")) && Heard.Contains(TEXT("Deep Deactivated")) && Heard.Contains(TEXT("Nested Deactivated")));
		TestTrue(*FString::Printf(TEXT("%s: Chapter was the last to deactivate (heard: %s)"), Case, *Heard), Heard.EndsWith(TEXT("Chapter Deactivated")));
		TestFalse(*FString::Printf(TEXT("%s: anything was started (heard: %s)"), Case, *Heard), Heard.Contains(TEXT(" Activated")));
		TestFalse(*FString::Printf(TEXT("%s: anything inside is Live"), Case),
			F.IsLive(TAG_StepGate_Inner) || F.IsLive(TAG_StepGate_Deep) || F.IsLive(TAG_StepGate_Nested) || F.IsLive(TAG_StepGate_Chapter));
		TestTrue(*FString::Printf(TEXT("%s: Chapter has the Deactivated fact"), Case), FQuestLifecycleQuery::IsDeactivated(F.WorldState, TAG_StepGate_Chapter));
		TestFalse(*FString::Printf(TEXT("%s: Chapter's run is still unfinished"), Case), FAccess::HasUnfinishedRun(F.Manager, TAG_StepGate_Chapter));
		TestNull(*FString::Printf(TEXT("%s: Inner still has an objective"), Case), F.LiveObjective(F.Inner));
		TestFalse(*FString::Printf(TEXT("%s: Gated or Source started"), Case), F.IsLive(TAG_StepGate_Gated) || F.IsLive(TAG_StepGate_Source));
	};

	{
		FChapterFixture F;
		if (!BuildARunningChapter(*this, F, WireEveryOutput)) return false;
		F.DeactivateWithInnerGraphs(TAG_StepGate_Chapter);
		CheckItEnded(F, TEXT("The Blueprint call"));
	}
	{
		// The Deactivate Quest node, reached from Source's outcome.
		FChapterFixture F;
		UQuestStepGateTestDeactivateQuest* Node = nullptr;
		FName Key;
		if (!BuildARunningChapter(*this, F, [&](FChapterFixture& F)
		{
			WireEveryOutput(F);
			Key = F.AddUtility(TAG_StepGate_Questline, Node);
			FAccess::AddTarget(Node, TAG_StepGate_Chapter);
			FAccess::SetInnerGraphs(Node, true);
			FAccess::WireOutcome(F.Source, TAG_StepGate_Done, Key);
		})) return false;
		if (!F.StartLive(*this, F.Source)) return false;
		F.Listener->Sequence.Reset();
		if (!F.CompleteObjective(*this, F.Source)) return false;

		// Source's own completion is heard first, and is not part of the claim.
		const FString Heard = F.Listener->SequenceText();
		TestTrue(*FString::Printf(TEXT("The node: Inner, Deep, and Nested were each heard to deactivate (heard: %s)"), *Heard),
			Heard.Contains(TEXT("Inner Deactivated")) && Heard.Contains(TEXT("Deep Deactivated")) && Heard.Contains(TEXT("Nested Deactivated")));
		TestTrue(*FString::Printf(TEXT("The node: Chapter was the last to deactivate (heard: %s)"), *Heard), Heard.EndsWith(TEXT("Chapter Deactivated")));
		TestFalse(TEXT("The node: anything inside is Live"), F.IsLive(TAG_StepGate_Inner) || F.IsLive(TAG_StepGate_Deep) || F.IsLive(TAG_StepGate_Chapter));
		TestFalse(TEXT("The node: Gated started"), F.IsLive(TAG_StepGate_Gated));
	}
	{
		// The same node with the option off leaves Chapter to its graph, which here stops nothing.
		FChapterFixture F;
		UQuestStepGateTestDeactivateQuest* Node = nullptr;
		FName Key;
		if (!BuildARunningChapter(*this, F, [&](FChapterFixture& F)
		{
			Key = F.AddUtility(TAG_StepGate_Questline, Node);
			FAccess::AddTarget(Node, TAG_StepGate_Chapter);
			FAccess::WireOutcome(F.Source, TAG_StepGate_Done, Key);
		})) return false;
		if (!F.StartLive(*this, F.Source)) return false;
		if (!F.CompleteObjective(*this, F.Source)) return false;
		TestTrue(TEXT("The node with the option off: Inner and Deep are still running"), F.IsLive(TAG_StepGate_Inner) && F.IsLive(TAG_StepGate_Deep));
		TestFalse(TEXT("The node with the option off: Chapter has the Deactivated fact"), FQuestLifecycleQuery::IsDeactivated(F.WorldState, TAG_StepGate_Chapter));
	}
	{
		// For a Step the option makes no difference: it is deactivated, and what its Deactivated output starts is started.
		FChapterFixture F;
		if (!BuildARunningChapter(*this, F, WireEveryOutput)) return false;
		F.DeactivateWithInnerGraphs(TAG_StepGate_Inner);
		TestEqual(TEXT("On a Step: what anybody heard"), F.Listener->SequenceText(), FString(TEXT("Inner Deactivated, Source Activated, Source Started")));
		TestTrue(TEXT("On a Step: Deep is still running, and Chapter with it"), F.IsLive(TAG_StepGate_Deep) && F.IsLive(TAG_StepGate_Chapter));
	}
	{
		// On a Quest that isn't active, nothing is followed either.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FAccess::WireDeactivatedToDeactivate(F.Chapter, TAG_StepGate_Source);
		F.Register();
		if (!F.StartLive(*this, F.Source)) return false;
		F.DeactivateWithInnerGraphs(TAG_StepGate_Chapter);
		TestTrue(TEXT("On a Quest that isn't active: what its Deactivated output deactivates is left running"), F.IsLive(TAG_StepGate_Source));
		F.Deactivate(TAG_StepGate_Chapter);
		TestFalse(TEXT("On a Quest that isn't active, without the option: what its Deactivated output deactivates is deactivated"), F.IsLive(TAG_StepGate_Source));
	}
	return true;
}

/** What a Quest's deactivation does besides the event: the order of its two kinds of wire, and what it lets go of, only once it really ends. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_AQuestThatIsDeactivatedLetsGo,
	"SimpleQuest.StepGate.AQuestLetsGoOfItsWaitAndItsOfferOnlyWhenItIsReallyDeactivated", QuestStepGateTest::Flags)
bool FQuestStepGate_AQuestThatIsDeactivatedLetsGo::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;

	{
		// The Deactivated output both stops Gated and starts it. The stop comes first, once, so Gated is left running.
		FChapterFixture F;
		if (!BuildARunningChapter(*this, F, [](FChapterFixture& F)
		{
			FAccess::WireDeactivatedToDeactivate(F.Chapter, TAG_StepGate_Inner);
			FAccess::WireDeactivatedToDeactivate(F.Chapter, TAG_StepGate_Deep);
			FAccess::WireDeactivatedToDeactivate(F.Chapter, TAG_StepGate_Gated);
			FAccess::WireDeactivated(F.Chapter, TAG_StepGate_Gated);
		})) return false;
		F.Deactivate(TAG_StepGate_Chapter);
		TestEqual(TEXT("Stops and starts the same Step: what anybody heard"), F.Listener->SequenceText(),
			FString(TEXT("Inner Deactivated, Deep Deactivated, Chapter Deactivated, Gated Activated, Gated Started")));
		TestTrue(TEXT("Stops and starts the same Step: Gated is left running"), F.IsLive(TAG_StepGate_Gated));
	}
	{
		// Chapter has started, has nothing running, and was activated again while its prerequisite is unmet, so it waits to start again.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FAccess::Prerequisites(F.Chapter).AddFactLeaf(TAG_StepGate_DoorOpen);
		FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		F.RequestActivation(TAG_StepGate_Chapter);
		if (!F.CompleteObjective(*this, F.Inner)) return false;
		F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
		F.RequestActivation(TAG_StepGate_Chapter);
		if (!TestTrue(TEXT("Waiting to start again: Chapter waits for its prerequisite"), F.IsWaiting(F.Chapter))) return false;
		if (!TestTrue(TEXT("Waiting to start again: Chapter has started and not finished"), FAccess::HasUnfinishedRun(F.Manager, TAG_StepGate_Chapter))) return false;

		F.Deactivate(TAG_StepGate_Chapter);
		TestFalse(TEXT("Waiting to start again: Chapter still waits once it is deactivated"), F.IsWaiting(F.Chapter));
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestFalse(TEXT("Waiting to start again: Inner started when the prerequisite was met after that"), F.IsLive(TAG_StepGate_Inner));
	}
	{
		// Chapter is offered by a Giver, which keeps a prerequisite status for it. Deactivated, it is no longer offered and the status goes.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		F.Offer(TAG_StepGate_Chapter);
		if (!TestTrue(TEXT("Offered: Chapter waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Chapter))) return false;
		if (!TestTrue(TEXT("Offered: quest state keeps a prerequisite status for Chapter"),
			F.QuestState->GetAllCachedPrereqStatus().Contains(TAG_StepGate_Chapter))) return false;

		F.Deactivate(TAG_StepGate_Chapter);
		TestFalse(TEXT("Offered: Chapter still waits for its Giver once it is deactivated"), F.IsPendingGiver(TAG_StepGate_Chapter));
		TestFalse(TEXT("Offered: quest state still keeps a prerequisite status for Chapter"),
			F.QuestState->GetAllCachedPrereqStatus().Contains(TAG_StepGate_Chapter));
	}
	{
		// The same offer, with a Step running inside Chapter. The Step keeps Chapter as it was, so the offer and its status stay.
		FChapterFixture F;
		if (!F.Build(*this)) return false;
		FAccess::AddEntry(F.Chapter, TAG_StepGate_Inner);
		F.Register();
		F.Offer(TAG_StepGate_Chapter);
		if (!F.StartLive(*this, F.Deep)) return false;
		if (!TestTrue(TEXT("Offered with a Step running: Chapter waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Chapter))) return false;
		if (!TestTrue(TEXT("Offered with a Step running: quest state keeps a prerequisite status for Chapter"),
			F.QuestState->GetAllCachedPrereqStatus().Contains(TAG_StepGate_Chapter))) return false;

		F.Deactivate(TAG_StepGate_Chapter);
		TestTrue(TEXT("Offered with a Step running: Chapter still waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Chapter));
		TestTrue(TEXT("Offered with a Step running: quest state still keeps a prerequisite status for Chapter"),
			F.QuestState->GetAllCachedPrereqStatus().Contains(TAG_StepGate_Chapter));
	}
	return true;
}

/**
 * Deactivating a Step a Giver is offering ends the offer, and the Step's record stops saying a giver offered it. It used to keep saying
 * so, and code that then activated the Step past its Giver had it wait on its prerequisites as an offered Step does.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_DeactivatedOfferIsOffTheRecord, "SimpleQuest.StepGate.DeactivatingAnOfferedStepTakesTheOfferOffItsRecord",
	QuestStepGateTest::Flags)
bool FQuestStepGate_DeactivatedOfferIsOffTheRecord::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;
	using FAccess = FQuestStepGateTestAccess;
	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	F.Offer(TAG_StepGate_Source);
	if (!TestTrue(TEXT("Source waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Source))) return false;
	if (!TestTrue(TEXT("Source's record says a giver offered it"), FAccess::WasOffered(F.Manager, F.Source))) return false;

	F.Deactivate(TAG_StepGate_Source);
	TestFalse(TEXT("Source waits for its Giver once it is deactivated"), F.IsPendingGiver(TAG_StepGate_Source));
	TestFalse(TEXT("Source's record says a giver offered it once it is deactivated"), FAccess::WasOffered(F.Manager, F.Source));

	// The Giver is still there, so the next activation is offered again, and the record says so again.
	F.RequestActivation(TAG_StepGate_Source);
	TestTrue(TEXT("Source waits for its Giver when it is activated again"), F.IsPendingGiver(TAG_StepGate_Source));
	TestTrue(TEXT("Source's record says a giver offered it when it is activated again"), FAccess::WasOffered(F.Manager, F.Source));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS


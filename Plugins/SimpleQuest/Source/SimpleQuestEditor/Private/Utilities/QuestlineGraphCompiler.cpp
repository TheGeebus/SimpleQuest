// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Utilities/QuestlineGraphCompiler.h"
#include "Graph/QuestTopology.h"

#include "GameplayTagsManager.h"
#include "ISimpleQuestEditorModule.h"
#include "SimpleQuestLog.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "Internationalization/TextPackageNamespaceUtil.h"
#include "Misc/PackageName.h"
#include "Misc/PackagePath.h"
#include "Misc/ScopeExit.h"
#include "Nodes/QuestlineNode_ContentBase.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/QuestlineNode_Step.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Nodes/QuestlineNode_Knot.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/Groups/QuestlineNode_PrerequisiteRuleEntry.h"
#include "Nodes/Groups/QuestlineNode_PrerequisiteRuleExit.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupEntry.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupExit.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteAnd.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteOr.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteNot.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteFactTag.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteOutcome.h"
#include "Nodes/Utility/QuestlineNode_SetBlocked.h"
#include "Nodes/Utility/QuestlineNode_ClearBlocked.h"
#include "Nodes/Utility/QuestlineNode_StartQuestline.h"
#include "Nodes/Utility/QuestlineNode_DeactivateQuest.h"
#include "Nodes/Utility/QuestlineNode_PrereqGate.h"
#include "Nodes/Utility/QuestlineNode_AddFact.h"
#include "Nodes/Utility/QuestlineNode_ClearFact.h"
#include "Nodes/Utility/QuestlineNode_RemoveFact.h"
#include "Nodes/Utility/QuestlineNode_Reward.h"
#include "Objectives/QuestObjective.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Quests/QuestlineGraph.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/QuestStep.h"
#include "Quests/Quest.h"
#include "Quests/QuestRewardNode.h"
#include "Quests/Types/PrerequisiteExpression.h"
#include "Quests/QuestPrereqRuleNode.h"
#include "Quests/SetBlockedNode.h"
#include "Quests/ClearBlockedNode.h"
#include "Quests/DeactivateQuestNode.h"
#include "Quests/StartQuestlineNode.h"
#include "Quests/PrereqGateNode.h"
#include "Quests/ActivationGroupListenerNode.h"
#include "Quests/ActivationGroupSetterNode.h"
#include "Quests/AddFactNode.h"
#include "Quests/ClearFactNode.h"
#include "Quests/RemoveFactNode.h"
#include "Quests/Types/QuestOutcomeTags.h"
#include "Rewards/LootTableReward.h"
#include "Rewards/QuestRewardBase.h"
#include "Rewards/RewardSetDataAsset.h"
#include "Serialization/ArchiveObjectCrc32.h"
#include "Toolkit/QuestlineGraphEditor.h"
#include "Types/QuestPinRole.h"
#include "UObject/Linker.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "Utilities/QuestlineGraphTraversalPolicy.h"
#include "Utilities/QuestOrdering.h"
#include "Utilities/QuestTagComposer.h"
#include "Utilities/SimpleQuestEditorUtils.h"


/**
 * Walks upstream from Pin through any chain of UQuestlineNode_Knot reroute nodes. Returns true if any
 * upstream path eventually lands on a UQuestlineNode_Entry by passing only through Knot nodes; false
 * otherwise. VisitedKnots guards against pathological knot-cycle authoring (shouldn't happen but cheap).
 */
static bool DoesPinReachEntryThroughKnots(const UEdGraphPin* Pin, TSet<const UEdGraphNode*>& VisitedKnots)
{
	if (!Pin) return false;

	for (const UEdGraphPin* UpstreamPin : Pin->LinkedTo)
	{
		if (!UpstreamPin) continue;
		const UEdGraphNode* UpstreamNode = UpstreamPin->GetOwningNode();
		if (!UpstreamNode) continue;

		if (Cast<UQuestlineNode_Entry>(UpstreamNode))
		{
			return true;
		}

		if (const UQuestlineNode_Knot* KnotNode = Cast<UQuestlineNode_Knot>(UpstreamNode))
		{
			if (VisitedKnots.Contains(KnotNode)) continue;
			VisitedKnots.Add(KnotNode);

			for (const UEdGraphPin* KnotInputPin : KnotNode->Pins)
			{
				if (KnotInputPin && KnotInputPin->Direction == EGPD_Input)
				{
					if (DoesPinReachEntryThroughKnots(KnotInputPin, VisitedKnots))
					{
						return true;
					}
				}
			}
		}
		// Any non-Entry, non-Knot upstream node halts this path - the cycle would be broken by
		// whatever lifecycle guard that node enforces on the second activation pass.
	}
	return false;
}

void FQuestlineGraphCompiler::FlattenRewardSets(const TArray<TSoftObjectPtr<URewardSetDataAsset>>& Sets, UObject* Outer,
	const FString& NamePrefix, const FString& ContextLabel, const UEdGraphNode* DiagnosticNode,	TArray<TObjectPtr<UQuestRewardBase>>& Out,
	const UObject* DiagnosticAsset)
{
	// The path stack is the recursion's business, not a caller's - both call sites pass exactly what they always did.
	TArray<const URewardSetDataAsset*> OnPath;
	FlattenRewardSetsInternal(Sets, Outer, NamePrefix, ContextLabel, DiagnosticNode, OnPath, Out, DiagnosticAsset);
}

void FQuestlineGraphCompiler::FlattenRewardSetsInternal(const TArray<TSoftObjectPtr<URewardSetDataAsset>>& Sets, UObject* Outer,
	const FString& NamePrefix, const FString& ContextLabel, const UEdGraphNode* DiagnosticNode, TArray<const URewardSetDataAsset*>& OnPath,
	TArray<TObjectPtr<UQuestRewardBase>>& Out, const UObject* DiagnosticAsset)
{
	for (int32 SetIndex = 0; SetIndex < Sets.Num(); ++SetIndex)
	{
		const URewardSetDataAsset* Set = Sets[SetIndex].LoadSynchronous();
		if (!Set)
		{
			// A reference that will not load is authored intent that cannot be honored. Granting fewer rewards than the
			// designer asked for is the one outcome worth refusing to produce quietly.
			AddWarning(FString::Printf(TEXT("Reward set '%s' on %s could not be loaded and was skipped - only the "
				"remaining rewards are granted."),
				*Sets[SetIndex].ToString(), *ContextLabel), DiagnosticNode, DiagnosticAsset);
			continue;
		}

		// ON THE CURRENT PATH, not merely seen before. Including the same base bundle from two sibling branches is a
		// designer's choice and grants twice; including one that already includes you never terminates.
		if (OnPath.Contains(Set))
		{
			AddWarning(FString::Printf(TEXT("Reward set '%s' on %s includes itself and was skipped - a set cannot "
				"include a set that already includes it."),
				*Set->GetName(), *ContextLabel), DiagnosticNode, DiagnosticAsset);
			continue;
		}

		// *** THE PREFIX GROWS ONE SEGMENT PER LEVEL, AND THAT IS A CRASH GUARD RATHER THAN TIDINESS. *** Recursing
		// with the caller's prefix would name a nested set's first reward exactly what the outer set's first reward is
		// already called, and two duplicates claiming one name in one Outer is a hard crash when their classes differ.
		// At depth zero this produces the same names it always did, so nothing already compiled churns.
		const FString NestedPrefix  = FString::Printf(TEXT("%s_%d"), *NamePrefix, SetIndex);
		const FString NestedContext = FString::Printf(TEXT("%s -> '%s'"), *ContextLabel, *Set->GetName());

		// DEPTH FIRST: an included set's contents land before this set's own rewards, which is the same rule the node
		// follows one level up. The label carries the chain so a failure two levels down is still findable.
		OnPath.Push(Set);
		FlattenRewardSetsInternal(Set->Sets, Outer, NestedPrefix, NestedContext, DiagnosticNode, OnPath, Out);
		OnPath.Pop();

		for (int32 RewardIndex = 0; RewardIndex < Set->Rewards.Num(); ++RewardIndex)
		{
			const TObjectPtr<UQuestRewardBase>& FromSet = Set->Rewards[RewardIndex];
			if (!FromSet)
			{
				// Null slots are preserved as null and skipped at runtime, the same as an authored gap.
				Out.Add(nullptr);
				continue;
			}

			// *** A TAKEN NAME IS A CRASH INSIDE DuplicateObject, NOT A RENAME. *** That makes a naming-scheme
			// regression unobservable: the editor dies inside Compile, before anything can report it or assert on it.
			// One lookup per reward at compile time converts that into an error a person can read - and, just as
			// importantly, into something a deliberate sabotage can demonstrate instead of merely killing the process.
			// It should never fire in correct operation: the name IS the reward's whole path, so a duplicate means the
			// path stopped being encoded somewhere above.
			const FString RewardName = FString::Printf(TEXT("%s_%d"), *NestedPrefix, RewardIndex);
			if (StaticFindObjectFast(nullptr, Outer, FName(*RewardName)))
			{
				AddError(FString::Printf(TEXT("Reward set flattening produced the duplicate subobject name '%s' on %s. "
					"This is a compiler fault in the nesting path rather than an authoring error; the reward was skipped."),
					*RewardName, *NestedContext), DiagnosticNode);
				continue;
			}

			Out.Add(DuplicateObject<UQuestRewardBase>(FromSet, Outer, *RewardName));
		}
	}
}

void FQuestlineGraphCompiler::WarnOnDeprecatedRewards(const TArray<TObjectPtr<UQuestRewardBase>>& Rewards, const FString& ContextLabel,
	const UEdGraphNode* DiagnosticNode, const UObject* DiagnosticAsset)
{
	for (const TObjectPtr<UQuestRewardBase>& Reward : Rewards)
	{
		if (!Reward) continue;

		// The reward decides whether there is a complaint and what it says; this decides only where it appears. That is
		// why there is no cast here: retiring a reward class is an override on that class, not a case added to the
		// compiler. A warning rather than an error on purpose - it fires on every compile until the authoring changes,
		// which is pressure an adopter can act on, where breaking their content outright would give them nothing to act on.
		const FString Complaint = Reward->DescribeDeprecation();
		if (!Complaint.IsEmpty())
		{
			AddWarning(FString::Printf(TEXT("A %s on %s %s."),
				*Reward->GetClass()->GetDisplayNameText().ToString(), *ContextLabel, *Complaint), DiagnosticNode, DiagnosticAsset);
		}
	}
}

/**
 * Duplicate a questline's authored QuestlineRewards onto OwnerGraph (the enclosing/root graph that owns all compiled
 * instances) and record them under IdentityName in OwnerGraph->CompiledQuestlineRewards, so the runtime can deliver and
 * advertise them without loading SourceGraph - which, for a linked questline, is never loaded at runtime. Mirrors the
 * per-node reward duplication the reward-node compile path uses (DuplicateObject with the owning graph as outer).
 */
void FQuestlineGraphCompiler::HarvestQuestlineRewards(const UQuestlineGraph* SourceGraph, UQuestlineGraph* OwnerGraph, FName IdentityName)
{
	if (!SourceGraph || !OwnerGraph || IdentityName.IsNone() || OwnerGraph->CompiledQuestlineRewards.Contains(IdentityName)) return;

	const TMap<FGameplayTag, FQuestRewardSet>& Authored = SourceGraph->GetQuestlineRewards();
	if (Authored.IsEmpty()) return;

	FQuestCompiledQuestlineRewards Compiled;
	for (const TPair<FGameplayTag, FQuestRewardSet>& OutcomePair : Authored)
	{
		// EMPTINESS IS NOW TWO QUESTIONS. An outcome carrying only referenced sets has no inline rewards, and the
		// original guard would have skipped it entirely - granting nothing, silently, for an outcome the designer
		// had authored rewards onto.
		if (!OutcomePair.Key.IsValid()) continue;
		if (OutcomePair.Value.Rewards.IsEmpty() && OutcomePair.Value.RewardSets.IsEmpty()) continue;

		FQuestRewardSet DuplicatedSet;
		DuplicatedSet.Rewards.Reserve(OutcomePair.Value.Rewards.Num());
		const FString OutcomeSegment = OutcomePair.Key.ToString().Replace(TEXT("."), TEXT("_"));
		const FString SourceSegment = IdentityName.ToString().Replace(TEXT("."), TEXT("_"));

		// REFERENCED SETS FIRST, in the order listed, then the inline rewards below - the same rule the Grant Rewards
		// node follows, through the same helper, so the two cannot drift apart.
		// No node to point at, so no clickable navigation token: questline-level rewards belong to the ASSET rather
		// than to any node. The label therefore has to carry enough to find them by hand, and an outcome tag alone
		// does not - across a Compile All the same outcome appears on many questlines. Name the questline too.
		const FString RewardContext = FString::Printf(TEXT("questline '%s' outcome '%s'"),
			*SourceGraph->GetName(), *OutcomePair.Key.ToString());

		FlattenRewardSets(OutcomePair.Value.RewardSets, OwnerGraph,
			FString::Printf(TEXT("QuestlineSetReward_%s_%s"), *SourceSegment, *OutcomeSegment),
			RewardContext, nullptr, DuplicatedSet.Rewards, SourceGraph);

		for (int32 RewardIndex = 0; RewardIndex < OutcomePair.Value.Rewards.Num(); ++RewardIndex)
		{
			// Outer is the GRAPH, so the name must be unique across everything this compile puts there - and this function
			// runs once PER SOURCE QUESTLINE, every one of them outering into the same graph. Two questlines sharing an
			// outcome would otherwise claim the same name, which is a hard crash when their reward classes differ.
			// IdentityName is the per-source key these are recorded under, so it is exactly the missing segment.
			const TObjectPtr<UQuestRewardBase>& Authored_Reward = OutcomePair.Value.Rewards[RewardIndex];
			const FString RewardName = FString::Printf(TEXT("QuestlineReward_%s_%s_%d"), *SourceSegment, *OutcomeSegment, RewardIndex);
			DuplicatedSet.Rewards.Add(Authored_Reward
				? DuplicateObject<UQuestRewardBase>(Authored_Reward, OwnerGraph, *RewardName)
				: nullptr);
		}

		// Before the move and after the inline rewards - this is the only point where the array is both complete
		// and still readable.
		WarnOnDeprecatedRewards(DuplicatedSet.Rewards, RewardContext, nullptr, SourceGraph);

		Compiled.RewardsByOutcome.Add(OutcomePair.Key, MoveTemp(DuplicatedSet));
	}

	if (Compiled.RewardsByOutcome.Num() > 0)
	{
		OwnerGraph->CompiledQuestlineRewards.Add(IdentityName, MoveTemp(Compiled));
	}
}

/**
 * Checksum archive that sees what a package save sees, and nothing else.
 *
 * FArchiveObjectCrc32 is not a persistent archive, so it walks Transient properties too. Those never reach the
 * .uasset, so comparing them makes the dirty guard report a change for state that was never going to be written -
 * an asset that would serialize byte-identically still gets marked dirty. CompiledEditorNodes is exactly this case:
 * rebuilt every compile, transient, and on every questline, which is why it moved the checksum universally.
 */
class FQuestCompiledCrc32 : public FArchiveObjectCrc32
{
public:
	virtual bool ShouldSkipProperty(const FProperty* InProperty) const override
	{
		if (InProperty && InProperty->HasAnyPropertyFlags(CPF_Transient | CPF_DuplicateTransient)) return true;
		return FArchiveObjectCrc32::ShouldSkipProperty(InProperty);
	}
};

/**
 * Re-home a display FText into the package that will actually save it, keeping its localization key.
 *
 * Compiled nodes copy their text from the authoring node, which for a linked questline lives in a DIFFERENT package.
 * UE stamps every saved FText with its owning package's localization namespace, and the default copy method mints a
 * NEW key whenever that namespace changes. So the text arrives carrying the source package's namespace, saving
 * re-keys it into this one, and the next compile drags the source namespace back in - a loop that rewrites the
 * .uasset on every compile with no authored change behind it. PreserveKey keeps existing translations attached.
 */
static FText RehomeDisplayText(const FText& Source, UObject* Target)
{
	if (Source.IsEmpty() || !Target) return Source;
	return TextNamespaceUtil::CopyTextToPackage(Source, Target,	TextNamespaceUtil::ETextCopyMethod::PreserveKey, true);
}

/**
 * Registers the per-outcome path facts for a questline ASSET identity (SimpleQuest.State.<AssetSegment>.Path.<Outcome>),
 * one per outcome the graph's Exit nodes can resolve with. Sibling to the state-leaf expansion WriteCompiledTagsIni
 * performs on every identity tag: state leaves are outcome-independent so they expand from the identity alone, while
 * path facts depend on which outcomes exist and have to be emitted here, where the graph is in hand. Without them the
 * runtime's path-mirror write resolves to an unregistered tag and silently no-ops - invisible at the write site, since
 * the fact simply never appears.
 */
static void RegisterAssetIdentityPathFacts(const UQuestlineGraph* Graph, FName IdentityName, TArray<FName>& OutCompiledTags)
{
	if (!Graph || !Graph->QuestlineEdGraph || IdentityName.IsNone()) return;

	for (const FName& OutcomeName : FSimpleQuestEditorUtilities::CollectExitOutcomeTagNames(Graph->QuestlineEdGraph))
	{
		const FName PathFact = FQuestTagComposer::MakeNodePathFact(IdentityName, OutcomeName);
		if (!PathFact.IsNone())
		{
			OutCompiledTags.AddUnique(PathFact);
		}
	}
}

/**
 * Checksums the compiled model into LABELED components: the ed-graph, the graph itself, then every compiled node in
 * sorted key order.
 *
 * Deliberately NOT a hand-listed set of fields - the checksum archive walks whatever serialization walks, which is
 * whatever the .uasset contains, so a compiled field added later is covered without anyone enrolling it here.
 *
 * The ed-graph gets its own entry even though the graph-level checksum already recurses into it, because that is the
 * one component that is compiler INPUT rather than output. Separating it means a mismatch can say which side moved.
 */
static void CompiledFingerprint(UQuestlineGraph* Graph, TMap<FName, uint32>& Out)
{
	Out.Reset();
	if (!Graph) return;

	if (Graph->QuestlineEdGraph)
	{
		FQuestCompiledCrc32 EdCrc;
		Out.Add(TEXT("EdGraph"), EdCrc.Crc32(Graph->QuestlineEdGraph));
	}

	FQuestCompiledCrc32 GraphCrc;
	Out.Add(TEXT("Graph"), GraphCrc.Crc32(Graph));

	for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Compiled : Graph->GetCompiledNodes())
	{
		FQuestCompiledCrc32 NodeCrc;
		Out.Add(Compiled.Key, Compiled.Value ? NodeCrc.Crc32(Compiled.Value) : 0u);
	}

	// Diagnostic only: split the graph-level checksum into one component per compiled container, so a mismatch names
	// the field instead of just the object. Built only when the log will actually show it - the strings are not free.
	if (UE_LOG_ACTIVE(LogSimpleQuestCompiler, Verbose))
	{
		auto CrcOf = [](const TArray<FString>& Parts) { return FCrc::StrCrc32(*FString::Join(Parts, TEXT("|"))); };
		TArray<FString> Parts;

		for (const FName& Tag : Graph->GetCompiledQuestTags()) Parts.Add(Tag.ToString());
		Out.Add(TEXT("G.CompiledQuestTags"), CrcOf(Parts)); Parts.Reset();

		for (const FName& Tag : Graph->GetEntryNodeTags()) Parts.Add(Tag.ToString());
		Out.Add(TEXT("G.EntryNodeTags"), CrcOf(Parts)); Parts.Reset();

		for (const FQuestCompiledNodeAlias& Alias : Graph->GetCompiledNodeAliases())
			Parts.Add(FString::Printf(TEXT("%s>%s"), *Alias.ContextualFName.ToString(), *Alias.AliasFName.ToString()));
		Out.Add(TEXT("G.CompiledNodeAliases"), CrcOf(Parts)); Parts.Reset();

		for (const FGameplayTag& Tag : Graph->GetOutwardSetterGroupTags()) Parts.Add(Tag.ToString());
		Out.Add(TEXT("G.OutwardSetterGroupTags"), CrcOf(Parts)); Parts.Reset();

		for (const FGameplayTag& Tag : Graph->GetListenerGroupTags()) Parts.Add(Tag.ToString());
		Out.Add(TEXT("G.ListenerGroupTags"), CrcOf(Parts)); Parts.Reset();

		// Key ORDER, not just membership - a TMap that holds the same pairs in a different layout serializes to
		// different bytes, and that is one of the candidate churn sources.
		for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : Graph->GetCompiledNodes())
			Parts.Add(FString::Printf(TEXT("%s=%s"), *Pair.Key.ToString(), Pair.Value ? *Pair.Value->GetName() : TEXT("null")));
		Out.Add(TEXT("G.CompiledNodesOrder"), CrcOf(Parts)); Parts.Reset();

		for (const TPair<FName, FQuestCompiledQuestlineRewards>& Source : Graph->GetCompiledQuestlineRewards())
		{
			for (const TPair<FGameplayTag, FQuestRewardSet>& Set : Source.Value.RewardsByOutcome)
			{
				for (const TObjectPtr<UQuestRewardBase>& Reward : Set.Value.Rewards)
					Parts.Add(FString::Printf(TEXT("%s/%s/%s"), *Source.Key.ToString(), *Set.Key.ToString(),
						Reward ? *Reward->GetName() : TEXT("null")));
			}
		}
		Out.Add(TEXT("G.CompiledQuestlineRewards"), CrcOf(Parts));
	}
}

/** Renders an object's saved properties as text, one per line, so two compiles can be diffed field by field. */
static FString DumpSavedProperties(UObject* Obj)
{
	if (!Obj) return FString();
	TStringBuilder<4096> Sb;
	for (TFieldIterator<FProperty> It(Obj->GetClass()); It; ++It)
	{
		FProperty* Prop = *It;
		if (!Prop || Prop->HasAnyPropertyFlags(CPF_Transient | CPF_DuplicateTransient)) continue;
		FString Value;
		Prop->ExportText_InContainer(0, Value, Obj, Obj, Obj, PPF_None);
		Sb << Prop->GetName() << TEXT(" = ") << Value << TEXT("\n");
	}
	return FString(Sb);
}

/** Logs only the lines that differ between two property dumps. Verbose-only; the dumps are large. */
static void LogPropertyDelta(const FString& GraphName, FName NodeKey, const FString& Before, const FString& After)
{
	TArray<FString> B, A;
	Before.ParseIntoArrayLines(B);
	After.ParseIntoArrayLines(A);
	for (int32 i = 0; i < FMath::Max(B.Num(), A.Num()); ++i)
	{
		const FString& Bl = B.IsValidIndex(i) ? B[i] : FString();
		const FString& Al = A.IsValidIndex(i) ? A[i] : FString();
		if (Bl != Al)
		{
			UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("  Delta '%s'/'%s':\n    was: %s\n    now: %s"),
				*GraphName, *NodeKey.ToString(), *Bl, *Al);
		}
	}
}

/** Logs every component that moved between two fingerprints, and returns whether any did. */
static bool FingerprintDiffers(const TMap<FName, uint32>& Before, const TMap<FName, uint32>& After, const FString& GraphName)
{
	bool bDiffers = false;
	for (const TPair<FName, uint32>& Entry : After)
	{
		const uint32* Prior = Before.Find(Entry.Key);
		if (!Prior)
		{
			UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("Fingerprint '%s': ADDED '%s'"), *GraphName, *Entry.Key.ToString());
			bDiffers = true;
		}
		else if (*Prior != Entry.Value)
		{
			UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("Fingerprint '%s': CHANGED '%s' (0x%08X -> 0x%08X)"),
				*GraphName, *Entry.Key.ToString(), *Prior, Entry.Value);
			bDiffers = true;
		}
	}
	for (const TPair<FName, uint32>& Entry : Before)
	{
		if (!After.Contains(Entry.Key))
		{
			UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("Fingerprint '%s': REMOVED '%s'"), *GraphName, *Entry.Key.ToString());
			bDiffers = true;
		}
	}
	return bDiffers;
}

uint32 FQuestlineGraphCompiler::ComputeSourceHash(UQuestlineGraph* Root)
{
	if (!Root) return 0;

	// FORWARD-only walk, deliberately: this answers "what does my compiled output depend on," which is this graph plus
	// everything it inlines. The module's CollectLinkedNeighborhood is bidirectional - correct for deciding what to
	// RECOMPILE, wrong here, because a parent editing its own graph would mark this child stale when nothing about the
	// child changed.
	TSet<UQuestlineGraph*> Seen;
	TArray<UQuestlineGraph*> Frontier;
	TMap<FString, uint32> CrcByPath;
	Frontier.Add(Root);

	while (Frontier.Num() > 0)
	{
		UQuestlineGraph* Current = Frontier.Pop(EAllowShrinking::No);
		if (!Current || Seen.Contains(Current) || !Current->QuestlineEdGraph) continue;
		Seen.Add(Current);

		FQuestCompiledCrc32 Crc;
		const uint32 GraphCrc = Crc.Crc32(Current->QuestlineEdGraph);
		CrcByPath.Add(Current->GetPathName(), GraphCrc);

		UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("SourceHash WALK '%s' = 0x%08X"), *Current->GetName(), GraphCrc);

		for (UEdGraphNode* Node : Current->QuestlineEdGraph->Nodes)
		{
			if (UQuestlineNode_LinkedQuestline* Linked = Cast<UQuestlineNode_LinkedQuestline>(Node))
			{
				if (UQuestlineGraph* Inner = Linked->LinkedGraph.LoadSynchronous()) Frontier.Add(Inner);
			}
		}
	}

	// Sorted by path so the result does not depend on traversal order - the compiler and the editor's status check reach
	// the same set by different routes, and an order-sensitive combine would make them disagree permanently.
	TArray<FString> Paths;
	CrcByPath.GenerateKeyArray(Paths);
	Paths.Sort();

	uint32 Combined = 0;
	for (const FString& Path : Paths) Combined = HashCombine(Combined, CrcByPath[Path]);
	return Combined;
}

// Keep the original per-compiler override point. The default resolves the module's policy
// on each classification, including for compilers that predate a factory change.
namespace
{
    class FModuleTraversal final : public FQuestlineGraphTraversalPolicy
    {
        static const FQuestlineGraphTraversalPolicy& Shared() { return ISimpleQuestEditorModule::Get().GetTraversalPolicy(); }
    public:
        bool IsExitNode(const UEdGraphNode* Node) const override { return Shared().IsExitNode(Node); }
        bool IsContentNode(const UEdGraphNode* Node) const override { return Shared().IsContentNode(Node); }
        bool IsPassThroughNode(const UEdGraphNode* Node) const override { return Shared().IsPassThroughNode(Node); }
        const UEdGraphPin* GetPassThroughOutputPin(const UEdGraphNode* Node) const override { return Shared().GetPassThroughOutputPin(Node); }
        const UEdGraphPin* GetPassThroughInputPin(const UEdGraphNode* Node) const override { return Shared().GetPassThroughInputPin(Node); }
    };
}

FQuestlineGraphCompiler::FQuestlineGraphCompiler()
    : TraversalPolicy(MakeUnique<FModuleTraversal>())
{
}

FQuestlineGraphCompiler::~FQuestlineGraphCompiler() = default;

// -------------------------------------------------------------------------------------------------
// Entry point
// -------------------------------------------------------------------------------------------------

static UQuestlineGraph* LoadSavedQuestline(const FAssetData& Asset)
{
	if (!Asset.IsValid()) return nullptr;
	const FPackagePath PackagePath = FPackagePath::FromPackageNameChecked(Asset.PackageName);
	if (!FPackageName::DoesPackageExist(PackagePath)) return nullptr;

	// Instance the on-disk package so LinkerLoad cannot return the draft already resident under its real path.
	const FName ReadbackName(*(TEXT("/Temp/SimpleQuestLegacy_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	FLinkerInstancingContext Instancing;
	Instancing.AddPackageMapping(Asset.PackageName, ReadbackName);
	FLoadPackageAsyncOptionalParams Params;
	Params.CustomPackageName = ReadbackName;
	Params.PackageFlags = PKG_ForDiffing;
	Params.InstancingContext = &Instancing;
	Params.LoadFlags = LOAD_DisableCompileOnLoad;
	const int32 Request = LoadPackageAsync(PackagePath, MoveTemp(Params));
	if (Request == INDEX_NONE) return nullptr;
	FlushAsyncLoading(Request);
	UPackage* Package = FindPackage(nullptr, *ReadbackName.ToString());
	if (!Package) return nullptr;
	// The snapshot is loaded. Release its linker so the editor can replace the original file immediately.
	ResetLoaders(Package);
	return FindObjectFast<UQuestlineGraph>(Package, Asset.AssetName);
}

FSoftObjectPath FQuestlineGraphCompiler::FindLegacyPlacementSource(const UQuestlineGraph& Parent,
	const FSoftObjectPath& ParentPath, const UQuestNodeBase& Placement,
	TFunctionRef<const UQuestlineGraph*(const UQuestlineGraph*)> ReadSavedGraph)
{
	const FGuid AuthoredGuid = Placement.GetAuthoredNodeGuid();
	const FGuid PlacementGuid = Placement.GetQuestGuid();
	if (!AuthoredGuid.IsValid() || !PlacementGuid.IsValid()) return {};

	TSet<FSoftObjectPath> ActiveAssets{ParentPath};
	TFunction<FSoftObjectPath(const UEdGraph*, const FGuid&)> Visit;
	Visit = [&](const UEdGraph* Graph, const FGuid& OuterChain) -> FSoftObjectPath
	{
		if (!Graph) return {};
		for (const UEdGraphNode* Node : Graph->Nodes)
		{
			if (const auto* Inline = Cast<UQuestlineNode_Quest>(Node))
			{
				const auto Found = Visit(Inline->GetInnerGraph(), OuterChain);
				if (!Found.IsNull()) return Found;
			}
			if (const auto* Linked = Cast<UQuestlineNode_LinkedQuestline>(Node))
			{
				const FGuid LinkedChain = CombineGuids(OuterChain, Linked->QuestGuid);
				if (Linked->QuestGuid == AuthoredGuid && LinkedChain == PlacementGuid)
					return Linked->LinkedGraph.ToSoftObjectPath();

				const UQuestlineGraph* Child = Linked->LinkedGraph.LoadSynchronous();
				if (!Child) continue;
				const FSoftObjectPath ChildPath(Child);
				if (ActiveAssets.Contains(ChildPath)) continue;
				Child = ReadSavedGraph(Child);
				if (!Child) continue;
				ActiveAssets.Add(ChildPath);
				const auto Found = Visit(Child->QuestlineEdGraph, LinkedChain);
				ActiveAssets.Remove(ChildPath);
				if (!Found.IsNull()) return Found;
			}
		}
		return {};
	};
	return Visit(Parent.QuestlineEdGraph, FGuid());
}

bool FQuestlineGraphCompiler::CompileForVerification(UQuestlineGraph& Copy, const UQuestlineGraph& Author)
{
	if (!Copy.GetOutermost()->HasAnyFlags(RF_Transient) || &Copy == &Author ||
		Copy.GetEffectiveID() != Author.GetEffectiveID()) return false;
	TGuardValue<ITransaction*> SuppressTransactions(GUndo, nullptr);
	TGuardValue<const UQuestlineGraph*> ScopedCopy(VerificationCopy, &Copy);
	TGuardValue<const UQuestlineGraph*> ScopedAuthor(VerificationAuthor, &Author);
	return Compile(&Copy);
}

bool FQuestlineGraphCompiler::ValidateIdentityOwner(const UQuestlineGraph& Source, const FString& Prefix,
	const UEdGraphNode* Placement)
{
	if (Prefix.IsEmpty())
	{
		AddError(FString::Printf(TEXT("Questline '%s' has an empty effective ID after sanitizing it."), *Source.GetPathName()), Placement);
		return false;
	}
	if (&Source == VerificationCopy) return ValidateIdentityOwner(*VerificationAuthor, Prefix, Placement);
	const FName Identity = FQuestTagComposer::MakeIdentityTag(Prefix, {});
	const FSoftObjectPath SourcePath(&Source);
	auto Reject = [&](const FSoftObjectPath& Other)
	{
		AddError(FString::Printf(TEXT("QuestlineID '%s' is already used by '%s' (while compiling '%s')."),
			*Prefix, *Other.ToString(), *SourcePath.ToString()), Placement);
		return false;
	};
	if (const FSoftObjectPath* Checked = CompileIdentityOwners.Find(Identity))
	{
		return *Checked == SourcePath || Reject(*Checked);
	}

	IAssetRegistry& Registry = FAssetRegistryModule::GetRegistry();
	if (Registry.IsLoadingAssets())
	{
		AddError(TEXT("Wait for the Asset Registry to finish scanning before compiling questlines."), Placement);
		return false;
	}
	FARFilter Filter;
	Filter.ClassPaths.Add(UQuestlineGraph::StaticClass()->GetClassPathName());
	Filter.bRecursiveClasses = true;
	TArray<FAssetData> Assets;
	Registry.GetAssets(Filter, Assets);
	TMap<FSoftObjectPath, TStrongObjectPtr<UQuestlineGraph>> Readbacks;
	const auto ReadSavedGraph = [&](const UQuestlineGraph* Loaded) -> const UQuestlineGraph*
	{
		if (!Loaded || !Loaded->GetOutermost()->IsDirty()) return Loaded;
		const FSoftObjectPath Path(Loaded);
		if (const auto* Snapshot = Readbacks.Find(Path)) return Snapshot->Get();
		return Readbacks.Add(Path, TStrongObjectPtr<UQuestlineGraph>(
			LoadSavedQuestline(Registry.GetAssetByObjectPath(Path, true)))).Get();
	};

	auto PublishedByGraph = [Identity](const UQuestlineGraph& Graph)
	{
		return Graph.GetCompiledIdentityTag() == Identity && Graph.HasPublishedIdentity();
	};
	auto PublishedOnDisk = [Identity](const FAssetData& Asset)
	{
		if (Asset.GetTagValueRef<FName>(TEXT("CompiledIdentityTag")) != Identity) return false;
		TArray<FString> Tags;
		Asset.GetTagValueRef<FString>(TEXT("CompiledQuestTags")).ParseIntoArray(Tags, TEXT("|"));
		return Tags.ContainsByPredicate([Identity](const FString& Tag) { return FName(*Tag) == Identity; });
	};
	const bool bOwnPublishedID = PublishedByGraph(Source) || PublishedOnDisk(Registry.GetAssetByObjectPath(SourcePath, true));

	auto ClaimsDirectly = [&](const FAssetData& Asset)
	{
		return PublishedOnDisk(Asset) ||
			FQuestTagComposer::MakeIdentityTag(SanitizeTagSegment(Asset.GetTagValueRef<FString>(TEXT("QuestlineEffectiveID"))), {}) == Identity;
	};
	auto ReservesPlacement = [&](const FAssetData& Asset)
	{
		TArray<FString> Owners, Placements;
		Asset.GetTagValueRef<FString>(TEXT("CompiledPlacementOwners")).ParseIntoArray(Owners, TEXT("|"));
		FString Key, Value;
		for (const FString& Owner : Owners)
		{
			if (!Owner.Split(TEXT("="), &Key, &Value) || FName(Key) != Identity) continue;
			const FSoftObjectPath OwnerPath(Value);
			return OwnerPath != SourcePath && OwnerPath.ResolveObject() != &Source;
		}
		// Older assets kept contextual placement IDs but omitted the source path. Find the exact
		// compiled placement's authored link in the saved parent if the child never published alone.
		if (bOwnPublishedID) return false;
		Asset.GetTagValueRef<FString>(TEXT("CompiledPlacementIdentities")).ParseIntoArray(Placements, TEXT("|"));
		return Placements.ContainsByPredicate([&](const FString& Pair)
		{
			if (!Pair.Split(TEXT("="), &Key, &Value) || FName(Value) != Identity) return false;
			const UQuestlineGraph* Parent = ReadSavedGraph(Cast<UQuestlineGraph>(Asset.GetAsset()));
			const auto* Placement = Parent ? Parent->GetCompiledNodes().FindRef(FName(Key)).Get() : nullptr;
			if (!Placement) return true;
			const FSoftObjectPath OwnerPath = FindLegacyPlacementSource(*Parent, Asset.GetSoftObjectPath(), *Placement, ReadSavedGraph);
			if (OwnerPath != SourcePath && OwnerPath.ResolveObject() != &Source) return true;

			// A saved draft can retarget the same wrapper GUID without republishing it. Confirm the
			// candidate against the children frozen in the compiled placement, not merely the wrapper's pin.
			TSet<FGuid> PublishedChildren;
			const FString PlacementPrefix = Key + TEXT(".");
			for (const auto& [ChildTag, Child] : Parent->GetCompiledNodes())
			{
				if (!Child || !ChildTag.ToString().StartsWith(PlacementPrefix)) continue;
				const FGuid Authored = Child->GetAuthoredNodeGuid();
				if (Authored.IsValid() && Child->GetQuestGuid() == CombineGuids(Placement->GetQuestGuid(), Authored))
					PublishedChildren.Add(Authored);
			}
			if (PublishedChildren.IsEmpty()) return true;

			const auto CanOwnPlacement = [&PublishedChildren](const UQuestlineGraph& Graph)
			{
				TSet<FGuid> Remaining = PublishedChildren;
				TArray<const UEdGraph*> Levels{ Graph.QuestlineEdGraph.Get() };
				while (!Levels.IsEmpty() && !Remaining.IsEmpty())
				{
					const UEdGraph* Level = Levels.Pop(EAllowShrinking::No);
					if (!Level) continue;
					for (const UEdGraphNode* Node : Level->Nodes)
					{
						if (const auto* QuestNode = Cast<UQuestlineNodeBase>(Node))
							Remaining.Remove(QuestNode->QuestGuid);
						if (const auto* Inline = Cast<UQuestlineNode_Quest>(Node)) Levels.Add(Inline->GetInnerGraph());
					}
				}
				return Remaining.IsEmpty();
			};
			const auto* SavedSource = Registry.GetAssetByObjectPath(SourcePath, true).IsValid() ? ReadSavedGraph(&Source) : &Source;
			if (!SavedSource || !CanOwnPlacement(*SavedSource)) return true;

			// Source Data preserves authored identities. If a second asset matches the same evidence,
			// leave the legacy reservation intact until the parent is successfully republished.
			for (const FAssetData& OtherAsset : Assets)
			{
				if (OtherAsset.GetSoftObjectPath() == SourcePath) continue;
				const auto* Other = Cast<UQuestlineGraph>(OtherAsset.GetAsset());
				if (!Other || Other == &Source) continue;
				const auto* SavedOther = Registry.GetAssetByObjectPath(OtherAsset.GetSoftObjectPath(), true).IsValid()
					? ReadSavedGraph(Other) : Other;
				if (!SavedOther || CanOwnPlacement(*SavedOther)) return true;
			}
			return false;
		});
	};

	for (const FAssetData& Asset : Assets)
	{
		const FSoftObjectPath Path = Asset.GetSoftObjectPath();
		const auto* Loaded = Cast<UQuestlineGraph>(Path.ResolveObject());
		const FAssetData OnDisk = Loaded ? Registry.GetAssetByObjectPath(Path, true) : Asset;
		if (Path != SourcePath && (ClaimsDirectly(Asset) || ClaimsDirectly(OnDisk) ||
			(Loaded && (PublishedByGraph(*Loaded) ||
				FQuestTagComposer::MakeIdentityTag(SanitizeTagSegment(Loaded->GetEffectiveID()), {}) == Identity))))
		{
			return Reject(Path);
		}
		if (Loaded)
		{
			if (const FSoftObjectPath* Owner = Loaded->CompiledPlacementOwners.Find(Identity))
			{
				if (*Owner != SourcePath && Owner->ResolveObject() != &Source) return Reject(Path);
			}
		}
		if (ReservesPlacement(Asset) || ReservesPlacement(OnDisk)) return Reject(Path);
	}

	// ── Validate questline-level rewards against the graph's top-level Exit outcomes ──
	// QuestlineRewards is keyed by outcome tag; each key MUST correspond to a top-level Exit's OutcomeTag on this graph.
	// A stale key (its Exit was retyped/removed) would silently grant nothing at runtime - refuse it at compile so the
	// designer fixes the key (re-picking preserves the reward values). Gather this graph's root-scope Exit outcomes once,
	// then check every authored key against them.
	if (Source.QuestlineRewards.Num() > 0)
	{
		TSet<FGameplayTag> TopLevelExitOutcomes;
		for (UEdGraphNode* Node : Source.QuestlineEdGraph->Nodes)
		{
			if (const UQuestlineNode_Exit* ExitNode = Cast<UQuestlineNode_Exit>(Node))
			{
				if (ExitNode->OutcomeTag.IsValid()) TopLevelExitOutcomes.Add(ExitNode->OutcomeTag);
			}
		}
		// Any-Outcome is a valid key that is NEVER an Exit outcome (it means "on every completion, regardless of
		// outcome"). Treat it as always-current so it isn't flagged as drift. Matches the details panel's picker + stale check.
		TopLevelExitOutcomes.Add(TAG_Outcome_AnyOutcome.GetTag());

		for (const TPair<FGameplayTag, FQuestRewardSet>& Pair : Source.QuestlineRewards)
		{
			// An entry grants through its inline rewards, its referenced sets, or both, the same two questions
			// HarvestQuestlineRewards asks. Checking only the inline array let an entry holding only sets, on a stale key,
			// compile clean and then never grant.
			if (Pair.Value.Rewards.IsEmpty() && Pair.Value.RewardSets.IsEmpty()) continue;
			if (!TopLevelExitOutcomes.Contains(Pair.Key))
			{
				AddError(FString::Printf(
					TEXT("[%s] Questline-level rewards are keyed on outcome '%s', but no top-level Exit node on this questline "
						 "resolves with that outcome. Re-key the reward entry to a current Exit outcome (its rewards carry over), "
						 "or remove it."),
					*Prefix, *Pair.Key.ToString()), Placement);
				return false;
			}
		}
	}

	CompileIdentityOwners.Add(Identity, SourcePath);
	return true;
}

bool FQuestlineGraphCompiler::Compile(UQuestlineGraph* InGraph)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(FQuestlineGraphCompiler_Compile);
    bVerifiedByNameOnly = false;

    bHasErrors = false;
    Messages.Reset();
    NumErrors = 0;
    NumWarnings = 0;
    DetectedTagRenames.Reset();
    RootGraph = InGraph;

    ON_SCOPE_EXIT
    {
        if (!InGraph || !bHasErrors) return;

        TArray<FString> Errors;
        for (const TSharedRef<FTokenizedMessage>& Message : Messages)
        {
            if (Message->GetSeverity() == EMessageSeverity::Error) Errors.Add(Message->ToText().ToString());
        }

        if (InGraph->LastCompileErrors != Errors)
        {
            InGraph->LastCompileErrors = MoveTemp(Errors);
            InGraph->MarkPackageDirty();
        }
    };

    if (!InGraph || !InGraph->QuestlineEdGraph)
    {
        AddError(TEXT("Invalid graph asset. QuestlineEdGraph is null."));
        return false;
    }

    const UPackage* SourcePackage = InGraph->GetOutermost();
    const bool bCanPublish = SourcePackage != GetTransientPackage() && !SourcePackage->HasAnyFlags(RF_Transient)
        && FPackageName::IsValidLongPackageName(SourcePackage->GetName());
    auto& Editor = ISimpleQuestEditorModule::Get();
    const bool bOwnsBatch = bCanPublish && Editor.BeginStandaloneCompileBatch();
    ON_SCOPE_EXIT { if (bOwnsBatch) Editor.EndCompileBatch(); };

	// A running play session keeps the compile it started with - the manager holds the previous instances and rewards, and
	// only the next session sees this one. Say so, because from the viewport nothing changed and that reads as a failed
	// compile rather than a deferred one.
	if (GEditor && GEditor->IsPlaySessionInProgress())
	{
		AddWarning(FString::Printf(TEXT("'%s' was compiled during a play session. The running session keeps the previous compile; "
			"this one takes effect the next time you play."), *InGraph->GetName()));
	}

	// Derive the effective questline ID; designer override takes priority, asset name is the fallback
	const FString TagPrefix = SanitizeTagSegment(InGraph->GetEffectiveID());

	// A QuestlineID of only whitespace is NOT IsEmpty(), so the asset-name fallback above never fires - and the sanitizer
	// trims it away to nothing. An empty prefix composes the tag "SimpleQuest.Questline." which the engine rejects for its
	// trailing period and SILENTLY substitutes with the bare root "SimpleQuest.Questline" - so every node would compile onto
	// a tag that is not this questline's, while the compile still reported success. Refuse it, exactly as an empty node
	// label is refused.
	if (TagPrefix.IsEmpty())
	{
		AddError(FString::Printf(
			TEXT("QuestlineID '%s' contains no usable characters - it reduces to an empty tag segment. Give it at least one "
				 "letter, digit or underscore, or clear the field entirely to fall back to the asset name."),
			*InGraph->QuestlineID));
		return false;
	}

    const FName RootAssetIdentityName = FQuestTagComposer::MakeIdentityTag(TagPrefix, {});
	CompileIdentityOwners.Reset();
	if (!ValidateIdentityOwner(*InGraph, TagPrefix)) return false;

    UE_LOG(LogSimpleQuestCompiler, Log, TEXT("Compile: starting '%s' (prefix='%s')"),
        *InGraph->GetName(),
        *TagPrefix);

    // ── Snapshot old GUID→Tag mapping for rename detection ────────
    TMap<FGuid, FName> OldTagsByGuid;
    for (const auto& [TagName, NodeInstance] : InGraph->CompiledNodes)
    {
        if (NodeInstance && NodeInstance->GetQuestGuid().IsValid())
        {
            OldTagsByGuid.Add(NodeInstance->GetQuestGuid(), TagName);
        }
    }
	CurrentOuterGuidChain = FGuid();

	// Clear parallel-path tracking so a fresh compile doesn't inherit stale data from a prior compile.
	DirectReachesByDest.Empty();
	GroupSetterSourcesByTag.Empty();
	GroupGetterDestsByTag.Empty();
	SetterEdNodeByGroupAndSource.Empty();
	GetterEdNodeByGroupAndDest.Empty();
	ImmediateContainerByTag.Empty();
	CurrentInnerContainerTag = NAME_None;
	CompiledSetterGroupTags.Reset();
	CompiledListenerGroupTags.Reset();
	
	// Fingerprint what is already compiled BEFORE tearing it down, so the end of the compile can tell whether anything
	// actually changed. Modify() is deliberately NOT called here: it dirties the package before the compile can possibly
	// know whether it will change anything, which is how eleven untouched assets end up wanting to be saved.
	TMap<FName, uint32> PreCompileFingerprint;
	CompiledFingerprint(InGraph, PreCompileFingerprint);
	const bool bPackageWasDirtyBeforeCompile = InGraph->GetPackage() && InGraph->GetPackage()->IsDirty();

	// Capture the previous property values before the publish step moves those nodes out of the asset.
	TMap<FName, FString> PreCompileNodeText;
	if (UE_LOG_ACTIVE(LogSimpleQuestCompiler, Verbose))
	{
		for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : InGraph->GetCompiledNodes())
		{
			PreCompileNodeText.Add(Pair.Key, DumpSavedProperties(Pair.Value));
		}
	}

	// Stage subobjects separately, in the asset's localization package. Keep the published objects there
	// under their existing names until validation has accepted the whole candidate.
	TStrongObjectPtr<UQuestlineGraph> Pending(NewObject<UQuestlineGraph>(InGraph, NAME_None, RF_Transient));
	TGuardValue<UQuestlineGraph*> PendingScope(PendingGraph, Pending.Get());
	AllCompiledNodes.Reset();
	AllCompiledEditorNodes.Reset();
	AllCompiledQuestTags.Reset();
	CompiledAliasFNamesByContextualTag.Empty();
	GraphExitRoutes.Reset();
	EntryDeactivationsByScope.Reset();
	LinkedAssetIdentities.Reset();

	// Compose the root asset's identity tag (SimpleQuest.Questline.<AssetSegment>) so any Exit visited at
	// the root asset's root scope can attribute its graph-resolution publish to this asset. Save/restore
	// around LinkedQuestline recursion (below) so inner asset Exits attribute to the linked asset instead.
	// Add to AllCompiledQuestTags so RegisterCompiledQuestTags expands the asset-identity state-leaf facts
	// (SimpleQuest.State.<AssetSegment>.{Live, Completed, ...}) at module init - required for the runtime
	// PublishGraphResolutions WSV write to land at a registered fact tag rather than no-op on an unregistered
	// one. The per-outcome path facts need the same treatment and cannot be expanded from the identity alone,
	// because which outcomes exist is a property of this graph's Exits.
	AllCompiledQuestTags.Add(RootAssetIdentityName);
	RegisterAssetIdentityPathFacts(InGraph, RootAssetIdentityName, AllCompiledQuestTags);
	CurrentAssetIdentityName = RootAssetIdentityName;

	// Stamp it on the asset as well, so consumers read the identity rather than rebuilding it. TagPrefix has already been
	// through SanitizeQuestlineTagSegment and the empty-ID asset-name fallback - neither of which runtime code can
	// perform - so a recomposed identity elsewhere can only be right by coincidence.
	Pending->CompiledIdentityTag = RootAssetIdentityName;

	// Resolve the root scope's replay setting once and stamp it, so the runtime can read a resolved bool instead of
	// re-deriving one from the authored tri-state it cannot resolve. The inner compile below takes the same value.
	const bool RootResettable = ResolveResettable(InGraph->GetResettableReplay(), false);
	Pending->bCompiledResettableReplay = RootResettable;

    // Refresh outcome pins on all step nodes so that changes to outcomes on an objective class are reflected without
    // the designer having to touch ObjectiveClass again.
    for (UEdGraphNode* Node : InGraph->QuestlineEdGraph->Nodes)
    {
        if (UQuestlineNode_Step* StepNode = Cast<UQuestlineNode_Step>(Node)) StepNode->RefreshOutcomePins();
    }

    // The graphs that have already been compiled. Provided to CompileGraph, which forwards it to all recursive calls.
    TArray<FString> VisitedAssetPaths;
    VisitedAssetPaths.Add(InGraph->GetPathName());

	TMap<FName, TArray<FQuestBoundaryCompletion>> BoundaryCompletionsByPath;

    // Start recursive compilation, working forward from the Start node.
    TArray<FName> EntryTags = CompileGraph(
    	InGraph->QuestlineEdGraph,
    	TagPrefix,
		{},
		BoundaryCompletionsByPath,
		VisitedAssetPaths,
		nullptr,
		RootResettable);
	
	Pending->EntryNodeTags = MoveTemp(EntryTags);
	EntryDeactivationsByScope.RemoveAndCopyValue(TagPrefix, Pending->EntryDeactivateNodeTags);

	// Both of these read the WHOLE compiled set, so they belong here rather than inside CompileGraph - that recurses
	// once per linked asset, and running them there walked an ever-growing accumulation on every pass.
	AssignAuthoredPositions();
	SortRoutingByAuthoredOrder();
	EmitParallelPathWarnings();

	Pending->CompiledNodes = MoveTemp(AllCompiledNodes);
	Pending->CompiledEditorNodes = MoveTemp(AllCompiledEditorNodes);
	Pending->CompiledQuestTags = MoveTemp(AllCompiledQuestTags);
	if (bHasErrors) return false;

	for (const auto& [Tag, Node] : Pending->CompiledNodes)
	{
		if (!Node) continue;
		if (const FName* OldTag = OldTagsByGuid.Find(Node->GetQuestGuid()); OldTag && *OldTag != Tag
			&& Editor.IsTagRenameAwaitingPublication(*InGraph, *OldTag))
		{
			AddError(FString::Printf(TEXT("Cannot publish '%s': the previous rename to '%s' is still waiting for DefaultGameplayTags.ini. Restore write access and compile again."),
				*Tag.ToString(), *OldTag->ToString()), Pending->CompiledEditorNodes.FindRef(Tag));
		}
		const UQuestNodeBase* Previous = InGraph->GetCompiledNodes().FindRef(Tag).Get();
		if (Previous && Previous->GetQuestGuid() == Node->GetQuestGuid()) continue;
		if ((Previous && Previous->GetQuestGuid().IsValid()) || FSimpleQuestEditorUtilities::IsReservedTagRenameSource(Tag))
		{
			AddError(FString::Printf(TEXT("Cannot publish '%s': its canonical tag belongs to another node or redirects old references."),
				*Tag.ToString()), Pending->CompiledEditorNodes.FindRef(Tag));
		}
	}
	if (bHasErrors) return false;
	
	// This graph's own questline-level rewards, harvested under its root identity (linked children are harvested
	// separately inside the LinkedQuestline recursion below, each under its own inner identity).
	HarvestQuestlineRewards(InGraph, Pending.Get(), RootAssetIdentityName);

	// This graph's OWN Entry-node Deactivated routing. The output-wiring loop handles the same pin for inner graphs
	// wrapped by a Quest container or a LinkedQuestline placement, landing it on those nodes' instances - a top-level
	// graph has no instance at its identity tag to carry it, so it is filed on the asset and dispatched by identity.
	// TagPrefix unqualified here, not TagPrefix + label: the root graph's own nodes compile directly under it.
	MergeEntryDeactivatedRouting(InGraph->QuestlineEdGraph, TagPrefix, VisitedAssetPaths,
		Pending->EntryDeactivatedActivateTags, Pending->EntryDeactivatedDeactivateTags);

	// Flatten contextual→alias map into the persisted pairs array. One entry per (Contextual, Alias) pair so a node with
	// N aliases produces N entries; nodes without aliases (top-level, no LinkedQuestline ancestors) produce none.
	for (const TPair<FName, TArray<FName>>& Entry : CompiledAliasFNamesByContextualTag)
	{
		for (const FName& AliasFName : Entry.Value)
		{
			FQuestCompiledNodeAlias Pair;
			Pair.ContextualFName = Entry.Key;
			Pair.AliasFName = AliasFName;
			Pending->CompiledNodeAliases.Add(Pair);
		}
	}
	Pending->OutwardSetterGroupTags = CompiledSetterGroupTags.Array();
	Pending->ListenerGroupTags = CompiledListenerGroupTags.Array();

	// Walk compiled placements after inline expansion. Only unconditional
	// synchronous paths are errors. Conditional edges remain runtime decisions.
	TSet<FName> Visited;
	TArray<FName> Active;
	const auto& Definitions = Pending->GetCompiledNodes();
	auto Walk = [&](auto&& Self, FName Key) -> bool
	{
		if (Visited.Contains(Key)) return true;
		const auto* Node = Definitions.FindRef(Key).Get();
		if (!Node || !Node->ForwardsImmediately() || !Node->GetPrerequisiteExpression().IsAlways()) return true;
		if (Active.Contains(Key))
		{
			Active.Add(Key);
			AddError(TEXT("Unconditional forward cycle: ") + FString::JoinBy(Active, TEXT(" -> "), [](FName K){ return K.ToString(); }));
			return false;
		}
		Active.Add(Key);
		for (FName Next : Node->GetNextNodesOnForward()) if (!Self(Self, Next)) return false;
		Active.Pop(EAllowShrinking::No);
		Visited.Add(Key);
		return true;
	};
	for (const auto& Pair : Definitions) if (!Walk(Walk, Pair.Key)) return false;
	RefuseOverlappingExitAttribution(Pending.Get());
	if (bHasErrors) return false;
	DetectAndRecordTagRenames(Pending.Get(), OldTagsByGuid);
	FString ObserverConflict;
	if (FSimpleQuestEditorUtilities::FindObserverTagRenameConflict(DetectedTagRenames, ObserverConflict))
	{
		DetectedTagRenames.Reset();
		AddError(ObserverConflict);
		return false;
	}
	if (!PublishCompiledGraph(*InGraph, *Pending))
	{
		DetectedTagRenames.Reset();
		return false;
	}

	// Phase 1 of container lifecycle alignment - compute structural reachability data so the downstream
	// lifecycle methods (SetQuestLive auto-propagation, path-aware giver gate, etc.) can branch on
	// structural containment rather than re-deriving it at runtime.
	ComputeContainerReachability(InGraph);
	BuildRewardManifest(InGraph);

	// Stamp the authoring input's checksum BEFORE the comparison below, so it sits inside the compared window: a source
	// edit moves the hash, the comparison sees it, and the asset dirties. Outside the window it would silently diverge
	// from what was saved and the status icon would report stale forever.
	InGraph->CompiledSourceHash = ComputeSourceHash(InGraph);
	const bool bClearedCompileErrors = !InGraph->LastCompileErrors.IsEmpty();
	InGraph->LastCompileErrors.Reset();
	
	// Dirty the package only if the compile actually produced something different. Two ordering constraints, both of them
	// load-bearing. It must come AFTER the naming pass, because only then do old and new nodes share names and the object
	// references inside them resolve to identical paths - before it, every reference differs and this could only ever
	// report "changed". And it must come after the LAST writer of compiled state, which is BuildRewardManifest, or those
	// writes land outside the compared window and the comparison silently answers a narrower question than it appears to.
	TMap<FName, uint32> PostCompileFingerprint;
	CompiledFingerprint(InGraph, PostCompileFingerprint);

	if (FingerprintDiffers(PreCompileFingerprint, PostCompileFingerprint, InGraph->GetName()))
	{
		InGraph->Modify();

		// Verbose-only: a checksum says a node moved but not which field. Pair the captured text against the fresh
		// object for every node whose checksum actually changed, so the log names the property.
		for (const TPair<FName, FString>& Prior : PreCompileNodeText)
		{
			const uint32* Was = PreCompileFingerprint.Find(Prior.Key);
			const uint32* Now = PostCompileFingerprint.Find(Prior.Key);
			if (Was && Now && *Was != *Now)
			{
				LogPropertyDelta(InGraph->GetName(), Prior.Key, Prior.Value,
					DumpSavedProperties(InGraph->GetCompiledNodes().FindRef(Prior.Key)));
			}
		}
	}
	else if (UPackage* Package = InGraph->GetPackage())
	{
		// Nothing observable changed. The subobjects are fresh instances but byte-identical in content, so a save would
		// write the same file - marking the asset dirty would only prompt the user to re-save what they already have.
		Package->SetDirtyFlag(bPackageWasDirtyBeforeCompile || bClearedCompileErrors);
	}
	
    UE_LOG(LogSimpleQuestCompiler, Log, TEXT("Compile: '%s' finished - %d node(s), %d tag(s), %d error(s), %d warning(s)"),
        *InGraph->GetName(),
        InGraph->CompiledNodes.Num(),
        InGraph->CompiledQuestTags.Num(),
        NumErrors,
        NumWarnings);

    if (bOwnsBatch)
    {
        Editor.RecordCompiledTagRenames(*InGraph, GetDetectedRenames());
        Editor.AccumulateCompiledDisplay(InGraph);
    }
    return true;
}

bool FQuestlineGraphCompiler::PublishCompiledGraph(UQuestlineGraph& Asset, UQuestlineGraph& Pending)
{
	auto VisitRewards = [](const UQuestlineGraph& Graph, auto Visit)
	{
		for (const auto& [Identity, Rewards] : Graph.CompiledQuestlineRewards)
		{
			for (const auto& [Outcome, Set] : Rewards.RewardsByOutcome)
			{
				for (UQuestRewardBase* Reward : Set.Rewards)
				{
					if (Reward) Visit(Reward);
				}
			}
		}
	};
	TSet<UObject*> Previous;
	for (const auto& [Tag, Node] : Asset.CompiledNodes)
	{
		if (Node && Node->GetOuter() == &Asset) Previous.Add(Node.Get());
	}
	VisitRewards(Asset, [&](UObject* Reward) { if (Reward->GetOuter() == &Asset) Previous.Add(Reward); });

	// Reuse the compiled exports' stable names. Check the entire destination before moving any published object.
	TArray<TPair<FName, UObject*>> Exports;
	for (const auto& [Tag, Node] : Pending.CompiledNodes)
	{
		if (Node) Exports.Emplace(FName(Tag.ToString().Replace(TEXT("."), TEXT("_"))), Node.Get());
	}
	VisitRewards(Pending, [&](UObject* Reward) { Exports.Emplace(Reward->GetFName(), Reward); });

	constexpr ERenameFlags Flags = REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional;
	TSet<FName> Names;
	for (const auto& [Name, Object] : Exports)
	{
		UObject* Existing = FindObjectFast<UObject>(&Asset, Name);
		if (Names.Contains(Name) || (Existing && !Previous.Contains(Existing)))
		{
			AddError(FString::Printf(TEXT("Cannot publish '%s': compiled subobject name '%s' is already in use."),
				*Asset.GetName(), *Name.ToString()));
			return false;
		}
		if (!Object->Rename(nullptr, &Asset, Flags | REN_Test))
		{
			AddError(FString::Printf(TEXT("Cannot publish '%s': compiled subobject '%s' cannot move into the asset."),
				*Asset.GetName(), *Name.ToString()));
			return false;
		}
		Names.Add(Name);
	}

	for (UObject* Object : Previous)
	{
		if (!Object->Rename(nullptr, GetTransientPackage(), Flags | REN_Test))
		{
			AddError(FString::Printf(TEXT("Cannot publish '%s': previous subobject '%s' is still loading."),
				*Asset.GetName(), *Object->GetName()));
			return false;
		}
	}

	// Resolve the candidate locally. The compiler override owns publication of the finished asset.
	UPackage* Package = Asset.GetPackage();
	const bool bHasRegistry = Package && Package != GetTransientPackage() && !Package->HasAnyFlags(RF_Transient);
	if (!MaterializeGraphIdentities(Pending, bHasRegistry || VerificationCopy)) return false;

	struct FExportLocation
	{
		UObject* Object;
		UObject* Outer;
		FName Name;
	};
	TArray<FExportLocation> Relocated;
	Relocated.Reserve(Previous.Num() + Exports.Num());
	const bool bRecordTransaction = GUndo && Asset.HasAnyFlags(RF_Transactional);
	const ERenameFlags MoveFlags = bRecordTransaction ? REN_DontCreateRedirectors | REN_DoNotDirty : Flags;
	if (bRecordTransaction)
	{
		// The compiled object pointers and their Outer/name changes must be restored by the same edit transaction.
		Asset.Modify(false);
	}
	auto Move = [&](UObject* Object, UObject* Outer, FName Name)
	{
		const FExportLocation Original{Object, Object->GetOuter(), Object->GetFName()};
		if (bRecordTransaction) Object->SetFlags(RF_Transactional);
		if ((Name.IsNone() || !FindObjectFast<UObject>(Outer, Name))
			&& Object->Rename(Name.IsNone() ? nullptr : *Name.ToString(), Outer, MoveFlags))
		{
			Relocated.Add(Original);
			return true;
		}

		for (int32 Index = Relocated.Num() - 1; Index >= 0; --Index)
		{
			const FExportLocation& Prior = Relocated[Index];
			const bool bRestored = Prior.Object->Rename(*Prior.Name.ToString(), Prior.Outer, Flags);
			ensureMsgf(bRestored, TEXT("Could not restore the compiled export '%s'."), *Prior.Name.ToString());
		}
		AddError(FString::Printf(TEXT("Cannot publish '%s': cannot move compiled subobject '%s'."),
			*Asset.GetName(), *Original.Name.ToString()));
		return false;
	};
	for (UObject* Object : Previous)
	{
		if (!Move(Object, GetTransientPackage(), NAME_None)) return false;
	}
	for (const auto& [Name, Object] : Exports)
	{
		if (!Move(Object, &Asset, Name)) return false;
	}

	Asset.CompiledPlacementOwners = CompileIdentityOwners;
	Asset.CompiledPlacementOwners.Remove(Pending.CompiledIdentityTag);
	Asset.CompiledIdentityTag = Pending.CompiledIdentityTag;
	Asset.bCompiledResettableReplay = Pending.bCompiledResettableReplay;
	Asset.CompiledNodes = MoveTemp(Pending.CompiledNodes);
	Asset.CompiledEditorNodes = MoveTemp(Pending.CompiledEditorNodes);
	Asset.CompiledQuestTags = MoveTemp(Pending.CompiledQuestTags);
	Asset.CompiledQuestlineRewards = MoveTemp(Pending.CompiledQuestlineRewards);
	Asset.CompiledNodeAliases = MoveTemp(Pending.CompiledNodeAliases);
	Asset.EntryNodeTags = MoveTemp(Pending.EntryNodeTags);
	Asset.EntryDeactivateNodeTags = MoveTemp(Pending.EntryDeactivateNodeTags);
	Asset.EntryDeactivatedActivateTags = MoveTemp(Pending.EntryDeactivatedActivateTags);
	Asset.EntryDeactivatedDeactivateTags = MoveTemp(Pending.EntryDeactivatedDeactivateTags);
	Asset.OutwardSetterGroupTags = MoveTemp(Pending.OutwardSetterGroupTags);
	Asset.ListenerGroupTags = MoveTemp(Pending.ListenerGroupTags);
    RegisterCompiledTags(&Asset);
	return true;
}


// -------------------------------------------------------------------------------------------------
// CompileGraph - recursive
// -------------------------------------------------------------------------------------------------

TArray<FName> FQuestlineGraphCompiler::CompileGraph(
	UEdGraph* Graph,
	const FString& TagPrefix,
	const TArray<FString>& AssetScopedAliasPrefixes,
	const TMap<FName, TArray<FQuestBoundaryCompletion>>& BoundaryCompletionsByPath,
	TArray<FString>& VisitedAssetPaths, TMap<FName, FQuestEntryRouteList>* OutEntryTagsByPath, bool bIncomingResettable)		
{
    if (!Graph) return {};

    for (UEdGraphNode* Node : Graph->Nodes)
    {
        if (!Node) continue;
        for (UEdGraphPin* Pin : Node->Pins)
        {
            if (!Pin || !QuestTopology::OverCapacity(*Pin, Pin->LinkedTo.Num())) continue;
            AddError(FString::Printf(TEXT("Multiple prerequisite sources on %s.%s (%s)"),
                *Node->GetPathName(), *Pin->PinName.ToString(), *TagPrefix), Node);
            return {};
        }
    }

    const auto* AssetRoot = Cast<UQuestlineGraph>(Graph->GetOuter());
	if (AssetRoot) ActivePlacementPrefixes.Add(AssetRoot, TagPrefix);
	ON_SCOPE_EXIT { if (AssetRoot) ActivePlacementPrefixes.Remove(AssetRoot); };

	TRACE_CPUPROFILER_EVENT_SCOPE(FQuestlineGraphCompiler_CompileGraph);
	
    // ---- Pass 1: label uniqueness, GUID write, tag assignment ----
    TArray<UQuestlineNode_ContentBase*> ContentNodes;
    TMap<UQuestlineNode_ContentBase*, UQuestNodeBase*> NodeInstanceMap;
    CompileNodeRegistration(Graph, TagPrefix, AssetScopedAliasPrefixes, BoundaryCompletionsByPath, VisitedAssetPaths, ContentNodes, NodeInstanceMap, bIncomingResettable);

    // ---- Pass 1b: setter nodes - create UQuestPrereqRuleNode monitors ----
    CompileGroupSetters(Graph, TagPrefix, VisitedAssetPaths);

    // ---- Pass 1c: utility nodes ----
    TArray<UQuestlineNode_UtilityBase*> UtilityEdNodes;
    CompileUtilityNodes(Graph, TagPrefix, VisitedAssetPaths, UtilityEdNodes);

    UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("CompileGraph: [%s] %d content, %d utility node(s)"),
        *TagPrefix,
        ContentNodes.Num(),
        UtilityEdNodes.Num());
    
    if (bHasErrors) return {};

    // ---- Stale pin diagnostic ----
    for (UQuestlineNode_ContentBase* ContentNode : ContentNodes)
    {
        for (UEdGraphPin* Pin : ContentNode->Pins)
        {
            if (Pin->bOrphanedPin && Pin->LinkedTo.Num() > 0)
            {
                const FString Label = ContentNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString();
                AddWarning(FString::Printf(
                    TEXT("[%s] Node '%s' has a stale pin '%s' with %d active connection(s). These wires will be ignored at runtime. Right-click the node to remove stale pins."),
                    *TagPrefix,
                    *Label,
                    *Pin->PinName.ToString(),
                    Pin->LinkedTo.Num()),
                    ContentNode);
            }
        }
    }

    // ---- Pass 2: output pin wiring ----
	CompileOutputWiring(ContentNodes, NodeInstanceMap, TagPrefix, BoundaryCompletionsByPath, VisitedAssetPaths);

	// ---- Collect activation group metadata for parallel-path analysis ----
	CollectActivationGroupMetadata(Graph, TagPrefix);

	// ---- Pass 2b: Forward output wiring for utility nodes in this graph placement ----
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		const FName UtilKey = FindCompiledUtilityKey(*Node, TagPrefix);
		if (UtilKey.IsNone()) continue;

		UQuestNodeBase* Inst = AllCompiledNodes.FindRef(UtilKey);
		if (!Inst) continue;

		Inst->NextNodesOnForward.Empty();
		Inst->NextNodesToDeactivateOnForward.Empty();
		Inst->BoundaryCompletionsOnForward.Empty();
		Inst->ResolvedGraphsOnForward.Empty();

		if (UEdGraphPin* ForwardPin = UQuestlineNodeBase::FindPinByRole(Node, EQuestPinRole::ExecForwardOut))
		{
			// Utility forward output may cross one or more wrapper Exits: capture both the next-tag list AND the
			// boundary-completion records the walk accumulates so HandleOnNodeForwardActivated can fire wrapper
			// completion (SetQuestResolved + FQuestEndedEvent) before the chain fans out. Without this, a utility
			// node placed before a wrapper Exit silently drops the wrapper's completion: host stays Live forever,
			// Path facts never emit, downstream Path-prereqs never satisfy.
			//
			// ForwardDeactivateTags is the destination split ResolvePinToTags already performs and this call site
			// used to throw away by passing no array: a wire from a forward output into a Deactivate input was
			// classified, found no home, and was dropped, so an Activation Group Exit wired to close a route did
			// nothing at all and said nothing about it. Collected here, it becomes NextNodesToDeactivateOnForward.
			TArray<FName> ForwardTags;
			TArray<FName> ForwardDeactivateTags;
			TArray<FQuestBoundaryCompletion> ForwardBoundaries;
			auto ForwardResolutions = ResolveCompilePin(ForwardPin, TagPrefix, BoundaryCompletionsByPath,
				VisitedAssetPaths, ForwardTags, ForwardBoundaries, nullptr, ForwardDeactivateTags);
			for (const FName& Tag : ForwardTags) Inst->NextNodesOnForward.Add(Tag);
			for (const FName& Tag : ForwardDeactivateTags) Inst->NextNodesToDeactivateOnForward.Add(Tag);
			for (const FQuestBoundaryCompletion& BC : ForwardBoundaries) Inst->BoundaryCompletionsOnForward.AddUnique(BC);
			if (!ForwardResolutions.IsEmpty())
			{
				GraphExitRoutes.FindOrAdd(UtilKey).Forward = MoveTemp(ForwardResolutions);
			}
		}
	}

    // ---- Resolve entry tags from the graph's Entry node ----
    TArray<FName> EntryTags = ResolveEntryTags(Graph, TagPrefix, BoundaryCompletionsByPath, VisitedAssetPaths, OutEntryTagsByPath);
    return EntryTags;
}

void FQuestlineGraphCompiler::CompileNodeRegistration(
	UEdGraph* Graph,
	const FString& TagPrefix,
	const TArray<FString>& AssetScopedAliasPrefixes,
	const TMap<FName, TArray<FQuestBoundaryCompletion>>& BoundaryCompletionsByPath,
	TArray<FString>& VisitedAssetPaths,
	TArray<UQuestlineNode_ContentBase*>& OutContentNodes,
	TMap<UQuestlineNode_ContentBase*, UQuestNodeBase*>& OutNodeInstanceMap,
	bool bIncomingResettable)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FQuestlineGraphCompiler_CompileNodeRegistration);
	
    TSet<FName> UsedLabels;

    for (UEdGraphNode* Node : Graph->Nodes)
    {
        UQuestlineNode_ContentBase* ContentNode = Cast<UQuestlineNode_ContentBase>(Node);
        if (!ContentNode) continue;
        OutContentNodes.Add(ContentNode);
    	
    	// LinkedQuestline's GetNodeTitle is driven by the referenced asset's name (so multiple placements of the same asset share
		// a title); use NodeLabel directly to guarantee per-placement uniqueness. Other content nodes' GetNodeTitle already reflects
		// NodeLabel via the base ContentBase path, so behavior is unchanged for them.
		const FString Label = Cast<UQuestlineNode_LinkedQuestline>(ContentNode)
			? SanitizeTagSegment(ContentNode->NodeLabel.ToString())
			: SanitizeTagSegment(ContentNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString());
    	
        if (Label.IsEmpty())
        {
            AddError(FString::Printf(TEXT("[%s] A content node has an empty label. All Quest and Step nodes must have a label before compiling."), *TagPrefix), ContentNode);
            continue;
        }
		const FName CanonicalLabel(*Label);
		if (UsedLabels.Contains(CanonicalLabel))
    	{
    		AddError(FString::Printf(TEXT("[%s] Duplicate node label '%s'. Labels must be unique within a graph."), *TagPrefix, *Label), ContentNode);
    		continue;
    	}

    	// Defensive overkill: every token FQuestTagComposer manages is reserved against label collision.
    	// AllNamespaces is the union of AllPrefixes / AllFullNamespaces / AllSuffixes / AllStateLeaves -- adding
    	// a new namespace, suffix, or leaf-kind to FQuestTagComposer extends ReservedSegments automatically with
    	// no edit here. Some entries (the fully-composed namespaces with embedded dots) can never match a
    	// single-segment label so they're effectively no-ops, but keeping them in the set is harmless and removes
    	// any "did I forget to update this?" risk class.
    	static const TSet<FString> ReservedSegments(FQuestTagComposer::AllNamespaces);
    	
    	if (ReservedSegments.Contains(Label))
    	{
    		AddWarning(FString::Printf(TEXT("[%s] Node label '%s' matches a reserved tag segment - compiles to an ambiguous tag (e.g. SimpleQuest.Questline.<...>.%s). "
				"Recommend renaming. (Warning only - compile proceeds.)"), *TagPrefix, *Label, *Label), ContentNode);
    	}
		UsedLabels.Add(CanonicalLabel);

    	// TagName computed up-front so wrapper branches can pass it as their inner CompileGraph's container tag
    	// (see CurrentInnerContainerTag save/restore below). Originally computed after the type-cascade; moved up
    	// so containment tracking can identify the just-being-compiled wrapper before recursing into its inner graph.
    	const FName TagName = MakeNodeTagName(TagPrefix, Label);

    	// Compute asset-scoped alias FNames for cross-asset routing. One per enclosing LinkedQuestline ancestor
    	// (excluding the top-level compile asset whose perspective IS TagName). Empty for top-level content. Each
    	// alias gets registered in AllCompiledQuestTags below alongside TagName so RequestGameplayTag can resolve
    	// them at the post-pass; the per-instance resolution happens in ComputeContainerReachability.
    	TArray<FName> AliasFNames;
    	AliasFNames.Reserve(AssetScopedAliasPrefixes.Num());
    	for (const FString& AliasPrefix : AssetScopedAliasPrefixes)
    	{
    		AliasFNames.Add(MakeNodeTagName(AliasPrefix, Label));
    	}
    	
    	// Effective per-run resettability: own flag wins, else inherit from above (asset / container / host).
    	const bool bNodeResettable = ResolveResettable(ContentNode->ResettableReplay, bIncomingResettable);
    	
        // Create the appropriate runtime instance
        UQuestNodeBase* Instance = nullptr;

    	if (UQuestlineNode_Quest* QuestEdNode = Cast<UQuestlineNode_Quest>(ContentNode))
    	{
            UQuest* QuestInstance = NewObject<UQuest>(PendingGraph);
    		if (QuestEdNode->GetInnerGraph())
    		{
    			TMap<FName, TArray<FQuestBoundaryCompletion>> InlineBoundaryCompletionsByPath;
    			ComputeInnerBoundaryMaps(QuestEdNode, TagPrefix, Label, BoundaryCompletionsByPath, VisitedAssetPaths, InlineBoundaryCompletionsByPath);

    			const FString InnerPrefix = TagPrefix + TEXT(".") + Label;
    			TMap<FName, FQuestEntryRouteList> InnerEntryByPath;

    			// Inline UQuest recursion stays within the current asset - no new asset-scope perspective is added.
    			// Each existing alias prefix gets ".Label" appended (the inline UQuest deepens the path inside every
    			// asset's perspective on this content). Stack length unchanged.
    			TArray<FString> InnerAliasPrefixes;
    			InnerAliasPrefixes.Reserve(AssetScopedAliasPrefixes.Num());
    			for (const FString& AliasPrefix : AssetScopedAliasPrefixes)
    			{
    				InnerAliasPrefixes.Add(AliasPrefix + TEXT(".") + Label);
    			}
    			
    			// Save/restore CurrentInnerContainerTag around the inner CompileGraph recursion so nested
    			// registrations record this UQuest as their immediate container. Mirrors the CurrentOuterGuidChain
    			// save/restore pattern in the LinkedQuestline branch below.
    			const FName PreviousContainer = CurrentInnerContainerTag;
    			CurrentInnerContainerTag = TagName;
    			QuestInstance->EntryStepTags = CompileGraph(QuestEdNode->GetInnerGraph(), InnerPrefix, InnerAliasPrefixes, InlineBoundaryCompletionsByPath, VisitedAssetPaths, &InnerEntryByPath, bNodeResettable);
				EntryDeactivationsByScope.RemoveAndCopyValue(InnerPrefix, QuestInstance->EntryDeactivateTags);
    			CurrentInnerContainerTag = PreviousContainer;

    			QuestInstance->EntryStepTagsByPath = MoveTemp(InnerEntryByPath);
    		}
    		Instance = QuestInstance;
    	}
        else if (UQuestlineNode_Step* StepNode = Cast<UQuestlineNode_Step>(ContentNode))
        {
            if (StepNode->ObjectiveClass.IsNull())
            {
                AddError(FString::Printf(TEXT("[%s] Step node '%s' has no Objective Class assigned."), *TagPrefix, *Label), ContentNode);
                continue;
            }
            const UClass* Objective = StepNode->ObjectiveClass.LoadSynchronous();
            if (!Objective || !Objective->IsChildOf(UQuestObjective::StaticClass()) || Objective->HasAnyClassFlags(CLASS_Abstract))
            {
                AddError(FString::Printf(TEXT("[%s] Step node '%s' cannot use Objective Class '%s'. Assign a concrete Objective class."),
                    *TagPrefix, *Label, *StepNode->ObjectiveClass.ToString()), ContentNode);
                continue;
            }
            UQuestStep* StepInstance = NewObject<UQuestStep>(PendingGraph);
            StepInstance->QuestObjective = StepNode->ObjectiveClass;
            StepInstance->TargetClasses = StepNode->TargetClasses;
            StepInstance->NumberOfElements = StepNode->NumberOfElements;
            StepInstance->TargetActors.Append(StepNode->TargetActors);
            StepInstance->PrerequisiteGateMode = StepNode->PrerequisiteGateMode;
        	StepInstance->ConfigAsset = StepNode->ConfigAsset;
            Instance = StepInstance;
        }
		else if (UQuestlineNode_LinkedQuestline* LinkedNode = Cast<UQuestlineNode_LinkedQuestline>(ContentNode))
		{
			if (LinkedNode->LinkedGraph.IsNull())
			{
				// Null LinkedGraph is valid - emit a UQuest instance with the node's own compiled tag so designers can
				// attach givers and reference the LinkedQuestline by tag before picking an asset. No inner routing
				// populates (empty EntryStepTags / NextNodesByPath); the instance behaves as an empty container
				// until an asset is picked and the graph recompiled. Warning is still issued so designers know the
				// compile is effectively incomplete.
				AddWarning(FString::Printf(TEXT("[%s] LinkedQuestline node '%s' has no asset assigned - runtime instance emitted with no inner routing; pick an asset to populate."),
					*TagPrefix,
					*Label),
					LinkedNode);
				{
					UQuest* LinkedInstance = NewObject<UQuest>(PendingGraph);
					LinkedInstance->bIsLinkedQuestlinePlacement = true;
					Instance = LinkedInstance;
				}
			}
			else
			{
				UQuestlineGraph* LinkedGraph = LinkedNode->LinkedGraph.LoadSynchronous();
				if (!LinkedGraph || !LinkedGraph->QuestlineEdGraph)
				{
					AddError(FString::Printf(TEXT("[%s] LinkedQuestline '%s' failed to load asset '%s'."),
						*TagPrefix,
						*Label,
						*LinkedNode->LinkedGraph.ToString()),
						LinkedNode);
					continue;
				}

				// Refresh outcome pins before reading them - the linked graph's Exit tags may have changed since this node
				// was last edited or loaded, without triggering PostLoad/PostEditChangeProperty on the parent. Runs once
				// per compile, per placement, which is cheap.
				// HQ-TX. Verification owns only its transient copy. Nested linked assets are read-only.
				if (!VerificationCopy || LinkedNode->GetTypedOuter<UQuestlineGraph>() == VerificationCopy)
					LinkedNode->RebuildOutcomePinsFromLinkedGraph();

				const FString LinkedPath = LinkedGraph->GetPathName();
				if (VisitedAssetPaths.Contains(LinkedPath))
				{
					// Reconstruct the cycle path for the error: slice VisitedAssetPaths from the cycling asset's prior entry to
					// the end, then close with the cycling asset name again. The cycle is a property of the chain as a whole -
					// this link is not uniquely at fault, it just happens to be the one that closes the loop during recursion.
					const int32 CycleStart = VisitedAssetPaths.IndexOfByKey(LinkedPath);
					FString CyclePath;
					for (int32 i = CycleStart; i < VisitedAssetPaths.Num(); ++i)
					{
						CyclePath += FPackageName::ObjectPathToObjectName(VisitedAssetPaths[i]);
						CyclePath += TEXT(" → ");
					}
					CyclePath += FPackageName::ObjectPathToObjectName(LinkedPath);

					AddError(FString::Printf(
						TEXT("LinkedQuestline cycle detected: compile chain [%s]. This link closes the cycle; it is valid in isolation, "
						"but any link in this chain must be removed for compilation to succeed. Use activation group setter/getter pairs for runtime "
						"loops across assets."),
						*CyclePath),
						LinkedNode);
					continue;
				}

				const FString LinkedAssetPrefix = SanitizeTagSegment(LinkedGraph->GetEffectiveID());
				if (!ValidateIdentityOwner(*LinkedGraph, LinkedAssetPrefix, LinkedNode)) continue;
				UQuest* QuestInstance = NewObject<UQuest>(PendingGraph);
				QuestInstance->bIsLinkedQuestlinePlacement = true;
				
				// Per-path boundary tag map for the linked graph. Keys are completion path identities as FNames (matching
				// the upstream pin name - outcome tag's full FName for static placements; sanitized PathName for dynamic
				// placements once Bundle Y lands). "Any Outcome" pin stored under NAME_None as a catch-all.
				TMap<FName, TArray<FQuestBoundaryCompletion>> LinkedBoundaryCompletionsByPath;
				ComputeInnerBoundaryMaps(LinkedNode, TagPrefix, Label, BoundaryCompletionsByPath, VisitedAssetPaths, LinkedBoundaryCompletionsByPath);

				// Compile the linked asset's graph as the UQuest's inner graph. TagPrefix for the inner compile is the
				// LinkedQuestline's own compiled path - same pattern as inline Quest. Linked content nodes' compiled tags
				// thus nest under this LinkedQuestline's tag (Quest.<ParentID>.<NodeLabel>.<InnerNodeLabel>), keeping a
				// stable per-parent namespace when the same linked asset is referenced from multiple places.
				VisitedAssetPaths.Add(LinkedPath);
				
				// Push the linked placement's GUID onto the chain so inner content nodes produce placement-unique compound
				// GUIDs. Save/restore with local so nested LinkedQuestlines accumulate correctly through multiple levels.
				const FGuid PreviousGuidChain = CurrentOuterGuidChain;
				CurrentOuterGuidChain = CombineGuids(CurrentOuterGuidChain, LinkedNode->QuestGuid);

				const FString InnerPrefix = TagPrefix + TEXT(".") + Label;
				TMap<FName, FQuestEntryRouteList> InnerEntryByPath;

				// LinkedQuestline recursion crosses an asset boundary - we add a new asset-scope perspective
				// (the linked asset's own QuestlineID prefix) AND every existing alias gets ".Label" appended
				// because from each previous asset's perspective, the LinkedQuestline placement is a node in
				// their content. Stack length grows by one.
				TArray<FString> InnerAliasPrefixes;
				InnerAliasPrefixes.Reserve(AssetScopedAliasPrefixes.Num() + 1);
				for (const FString& AliasPrefix : AssetScopedAliasPrefixes)
				{
					InnerAliasPrefixes.Add(AliasPrefix + TEXT(".") + Label);
				}
				InnerAliasPrefixes.Add(LinkedAssetPrefix);
				
				// Save/restore CurrentInnerContainerTag around the linked inner CompileGraph so nested
				// registrations record this LinkedQuestline placement as their immediate container.
				const FName PreviousContainer = CurrentInnerContainerTag;
				CurrentInnerContainerTag = TagName;

				// Save/restore CurrentAssetIdentityName around the linked inner CompileGraph so any Exits
				// inside the linked asset attribute their graph-resolution publish to the linked asset's
				// identity tag (not the outer asset's). Symmetric save/restore with CurrentInnerContainerTag.
				// Linked asset identity also added to AllCompiledQuestTags so its state-leaf facts get
				// registered at module init even when the inner asset isn't auto-loaded standalone - outer
				// asset's compile is the sole source of registration in that scenario.
				const FName LinkedAssetIdentityName = FQuestTagComposer::MakeIdentityTag(LinkedAssetPrefix, {});
				AllCompiledQuestTags.AddUnique(LinkedAssetIdentityName);
				RegisterAssetIdentityPathFacts(LinkedGraph, LinkedAssetIdentityName, AllCompiledQuestTags);
				const TGuardValue<FName> AssetIdentityScope(CurrentAssetIdentityName, LinkedAssetIdentityName);

				// Bridge the placement to its inner asset identity: the same tag HarvestQuestlineRewards files the inner
				// questline's rewards under (below), so a query resolving this wrapper by its contextual tag can reach them.
				LinkedAssetIdentities.Add(QuestInstance, LinkedAssetIdentityName);

				QuestInstance->EntryStepTags = CompileGraph(LinkedGraph->QuestlineEdGraph, InnerPrefix, InnerAliasPrefixes, LinkedBoundaryCompletionsByPath, VisitedAssetPaths, &InnerEntryByPath, ResolveResettable(LinkedGraph->GetResettableReplay(), bNodeResettable));
				EntryDeactivationsByScope.RemoveAndCopyValue(InnerPrefix, QuestInstance->EntryDeactivateTags);

				// Harvest the linked questline's own questline-level rewards onto the root graph under the linked asset's
				// identity, so they deliver/advertise at runtime even though the linked asset is never loaded then.
				HarvestQuestlineRewards(LinkedGraph, PendingGraph, LinkedAssetIdentityName);

				CurrentInnerContainerTag = PreviousContainer;

				QuestInstance->EntryStepTagsByPath = MoveTemp(InnerEntryByPath);

				CurrentOuterGuidChain = PreviousGuidChain;
				VisitedAssetPaths.RemoveSingleSwap(LinkedPath);
				
				Instance = QuestInstance;
			}
		}
        
    	if (!Instance) continue;

    	Instance->QuestContentGuid = CombineGuids(CurrentOuterGuidChain, ContentNode->QuestGuid);
    	Instance->AuthoredNodeGuid = ContentNode->QuestGuid;
    	Instance->NodeInfo.DisplayName = RehomeDisplayText(ContentNode->NodeLabel, Instance);
    	Instance->bResettableReplay = bNodeResettable;
    	// Copied straight through, with no inherit walk - unlike resettability, a bias is meaningful only against the
    	// siblings it sits with, so there is nothing for an ancestor to contribute.
    	Instance->NodeInfo.OrderBias = ContentNode->OrderBias;
    	
    	// For LinkedQuestline nodes, fall back per-field to the inner asset's class defaults when the
    	// outer node leaves the corresponding field empty/null. Outer overrides where authored, inner
    	// fills the gap. Designers can rely on inner being the project-wide default for the questline
    	// while still per-instance-overriding specific fields per context.
    	if (UQuestlineNode_LinkedQuestline* LinkedNode = Cast<UQuestlineNode_LinkedQuestline>(ContentNode))
    	{
    		UQuestlineGraph* InnerAsset = LinkedNode->LinkedGraph.LoadSynchronous();
    		Instance->DisplayName = RehomeDisplayText((LinkedNode->DisplayName.IsEmpty() && InnerAsset) ? InnerAsset->DisplayName : LinkedNode->DisplayName, Instance);
    		Instance->Description = RehomeDisplayText((LinkedNode->Description.IsEmpty() && InnerAsset) ? InnerAsset->Description : LinkedNode->Description, Instance);
    		Instance->DisplayData = (!LinkedNode->DisplayData && InnerAsset) ? InnerAsset->DisplayData : LinkedNode->DisplayData;
    	}
    	else
    	{
    		Instance->DisplayName = RehomeDisplayText(ContentNode->DisplayName, Instance);
    		Instance->Description = RehomeDisplayText(ContentNode->Description, Instance);
    		Instance->DisplayData = ContentNode->DisplayData;
    	}
    	
        AllCompiledQuestTags.Add(TagName);
    	for (const FName& AliasFName : AliasFNames)
    	{
    		AllCompiledQuestTags.AddUnique(AliasFName);
    	}
    	if (!AliasFNames.IsEmpty())
    	{
    		CompiledAliasFNamesByContextualTag.Add(TagName, AliasFNames);
    	}

    	// Containment tracking - record the just-registered instance under whatever wrapper is currently being
    	// expanded. NAME_None means root level (no enclosing wrapper).
    	if (CurrentInnerContainerTag != NAME_None)
    	{
    		ImmediateContainerByTag.Add(TagName, CurrentInnerContainerTag);
    	}

        // Register path identities: both the raw outcome tag (when path is static) and the per-node path fact
    	if (const UQuestlineNode_Step* QuestStepNode = Cast<UQuestlineNode_Step>(ContentNode))
    	{
    		if (!QuestStepNode->ObjectiveClass.IsNull())
    		{
    			TArray<FObjectivePathDescriptor> Paths =
					FSimpleQuestEditorUtilities::DiscoverObjectivePaths(QuestStepNode->ObjectiveClass.LoadSynchronous());
    			for (const FObjectivePathDescriptor& Desc : Paths)
    			{
    				// Static (registered-tag) identities re-added to AllCompiledQuestTags so they remain picker-
    				// visible across compiles. Dynamic (bare designer / auto-numbered) identities are NOT added.
    				// They aren't registered FGameplayTag names, and would land at the root of the tag manager
    				// where the INI write would auto-decorate them with state-fact suffixes (Live, Completed,
    				// etc.). Provenance is captured at the source by DiscoverObjectivePaths via the K2 node's
    				// ResolvePathIdentity out-param, so a designer typing a dotted PathName cannot defeat it.
    				if (Desc.IsRegisteredTag())
    				{
    					AllCompiledQuestTags.AddUnique(Desc.Identity);
    				}
    				else
    				{
    					UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("CompileNodeRegistration[%s]: skipping bare PathIdentity '%s' "
							"(dynamic - not registering at tag manager root)"), *TagName.ToString(), *Desc.Identity.ToString());
    				}
    				// The path-fact tag is always properly namespaced (SimpleQuest.State.<Quest>.Path.<PathID>),
    				// so registering it never causes pollution regardless of static / dynamic provenance.
    				AllCompiledQuestTags.AddUnique(FQuestTagComposer::MakeNodePathFact(TagName, Desc.Identity));
    			}
    		}
    	}
        
        AllCompiledNodes.Add(TagName, Instance);
        AllCompiledEditorNodes.Add(TagName, ContentNode);
        OutNodeInstanceMap.Add(ContentNode, Instance);
    }
}

void FQuestlineGraphCompiler::CompileGroupSetters(UEdGraph* Graph, const FString& TagPrefix, TArray<FString>& VisitedAssetPaths)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FQuestlineGraphCompiler_CompileGroupSetters);
	
    // ---- Prerequisite Rule Entries: compile each Entry's Enter-pin expression subtree into a runtime Monitor ----
	TMap<FGameplayTag, TArray<UQuestlineNode_PrerequisiteRuleEntry*>> PrereqEntriesByTag;

	for (UEdGraphNode* Node : Graph->Nodes)
	{
	    if (UQuestlineNode_PrerequisiteRuleEntry* Entry = Cast<UQuestlineNode_PrerequisiteRuleEntry>(Node))
	    {
	        if (!Entry->GroupTag.IsValid())
	        {
	            AddWarning(FString::Printf(TEXT("[%s] A Prerequisite Rule Entry has no rule tag set and will be skipped."), *TagPrefix), Entry);
	            continue;
	        }
	        PrereqEntriesByTag.FindOrAdd(Entry->GroupTag).Add(Entry);
	    }
	}

	for (auto& [RuleTag, Entries] : PrereqEntriesByTag)
	{
		// Duplicate-tag detection: one Entry per tag is the contract. Multiple Entries would create a silent race where only
		// the first-compiled definition takes effect. Emit a tokenized error with clickable navigation to each offending Entry.
		if (Entries.Num() > 1)
		{
			TSharedRef<FTokenizedMessage> Msg = FTokenizedMessage::Create(EMessageSeverity::Error);
			Msg->AddToken(FTextToken::Create(FText::FromString(
				FString::Printf(TEXT("[%s] Prerequisite Rule tag '%s' is defined by %d Entries - rule names must be unique. Offending Entries:"),
					*TagPrefix, *RuleTag.GetTagName().ToString(), Entries.Num()))));

			for (UQuestlineNode_PrerequisiteRuleEntry* OffendingEntry : Entries)
			{
				AddNodeNavigationToken(Msg, OffendingEntry);
			}

			Messages.Add(Msg);
			bHasErrors = true;
			NumErrors++;
			UE_LOG(LogSimpleQuestCompiler, Error,
				TEXT("QuestlineGraphCompiler: Prerequisite Rule tag '%s' has %d Entries - rule names must be unique."),
				*RuleTag.GetTagName().ToString(), Entries.Num());

			continue;  // Skip Monitor creation for this tag - asset is in error state.
		}
		
	    UQuestPrereqRuleNode* Monitor = NewObject<UQuestPrereqRuleNode>(PendingGraph);
	    Monitor->GroupTag = RuleTag;
		Monitor->AuthoredNodeGuid = Entries[0]->QuestGuid;

	    UQuestlineNode_PrerequisiteRuleEntry* PrimaryEntry = Entries[0];
	    if (Entries.Num() > 1)
	    {
	        UE_LOG(LogSimpleQuestCompiler, Verbose,
	            TEXT("CompileGroupSetters: [%s] rule tag '%s' has %d Entries - using first; duplicate detection pass will error in 4.c."),
	            *TagPrefix, *RuleTag.GetTagName().ToString(), Entries.Num());
	    }

	    if (UEdGraphPin* EnterPin = PrimaryEntry->GetPinByRole(EQuestPinRole::PrereqIn))
	    {
	        if (EnterPin->LinkedTo.Num() > 0)
	        {
	            Monitor->Expression = CompilePrerequisiteExpression(EnterPin, TagPrefix, VisitedAssetPaths);
	        }
	    }

	    const FName RuleTagName = RuleTag.GetTagName();
	    AllCompiledNodes.Add(RuleTagName, Monitor);
		
		// No entry-tag registration: rule monitors subscribe at instance lifetime via OnRegisteredWithManager,
		// not at entry-tag fire time. Mirrors UActivationGroupListenerNode's always-armed semantic.
		
	    TArray<FGameplayTag> LeafTags;
	    Monitor->Expression.CollectLeafTags(LeafTags);
	    UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("CompileGroupSetters: [%s] prereq rule '%s' - expression with %d leaf(s)"),
	        *TagPrefix, *RuleTagName.ToString(), LeafTags.Num());
	}

    // ---- Activation Group Entries: each Entry publishes a tag when its Activate input arrives; compile to runtime instance ----
    for (UEdGraphNode* Node : Graph->Nodes)
    {
        UQuestlineNode_ActivationGroupEntry* Setter = Cast<UQuestlineNode_ActivationGroupEntry>(Node);
        if (!Setter) continue;

    	if (!Setter->GroupTag.IsValid())
    	{
    		AddWarning(FString::Printf(TEXT("[%s] An Activation Group Setter has no GroupTag set and will be skipped."), *TagPrefix), Setter);
    		continue;
    	}

    	CompiledSetterGroupTags.Add(Setter->GroupTag);

        UActivationGroupSetterNode* Inst = NewObject<UActivationGroupSetterNode>(PendingGraph);
    	Inst->GroupTag = Setter->GroupTag;
    	Inst->AuthoredNodeGuid = Setter->QuestGuid;

        const FName UtilKey = MakeUtilityKey(*Node, TagPrefix);
        AllCompiledNodes.Add(UtilKey, Inst);
        AllCompiledEditorNodes.Add(UtilKey, Node);

    	UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("CompileGroupSetters: [%s] activation setter '%s' - key='%s'"),
			*TagPrefix,
			*Setter->GroupTag.GetTagName().ToString(),
			*UtilKey.ToString());
    }

    // ---- Activation Group Exits: source nodes - subscribe to the group tag, add to entry tags for graph-start activation ----
    for (UEdGraphNode* Node : Graph->Nodes)
    {
        UQuestlineNode_ActivationGroupExit* Getter = Cast<UQuestlineNode_ActivationGroupExit>(Node);
        if (!Getter) continue;

        if (!Getter->GroupTag.IsValid())
        {
            AddWarning(FString::Printf(TEXT("[%s] An Activation Group Getter has no GroupTag set and will be skipped."), *TagPrefix), Getter);
            continue;
        }

    	CompiledListenerGroupTags.Add(Getter->GroupTag);

        UActivationGroupListenerNode* Inst = NewObject<UActivationGroupListenerNode>(PendingGraph);
    	Inst->GroupTag = Getter->GroupTag;
    	Inst->AuthoredNodeGuid = Getter->QuestGuid;

		const FName UtilKey = MakeUtilityKey(*Node, TagPrefix);
    	AllCompiledNodes.Add(UtilKey, Inst);
    	AllCompiledEditorNodes.Add(UtilKey, Node);

    	// Listeners are NOT registered as graph entry routes - subscription happens at instance lifetime via
    	// OnRegisteredWithManager (the always-armed semantic). The previous OutGetterEntryTags.Add line caused
    	// wrapper-Listener loop bugs by re-firing ActivateInternal each wrapper iteration; the signal path
    	// handles activation cleanly without that registration.

    	UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("CompileGroupSetters: [%s] activation listener '%s' - key='%s'"),
			*TagPrefix,
			*Getter->GroupTag.GetTagName().ToString(),
			*UtilKey.ToString());
    }
}

void FQuestlineGraphCompiler::CompileUtilityNodes(
	UEdGraph* Graph,
	const FString& TagPrefix,
	TArray<FString>& VisitedAssetPaths,
	TArray<UQuestlineNode_UtilityBase*>& OutUtilityEdNodes)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FQuestlineGraphCompiler_CompileUtilityNodes);

    for (UEdGraphNode* Node : Graph->Nodes)
    {
        UQuestlineNode_UtilityBase* UtilEdNode = Cast<UQuestlineNode_UtilityBase>(Node);
        if (!UtilEdNode) continue;

        UQuestNodeBase* Instance = nullptr;

    	if (UQuestlineNode_SetBlocked* BlockNode = Cast<UQuestlineNode_SetBlocked>(UtilEdNode))
    	{
            USetBlockedNode* Inst = NewObject<USetBlockedNode>(PendingGraph);
    		Inst->TargetQuestTags = BlockNode->TargetQuestTags;
    		Inst->bAlsoDeactivateTargets = BlockNode->bAlsoDeactivateTargets;
    		Inst->AuthoredNodeGuid = BlockNode->QuestGuid;
    		Instance = Inst;
    	}
    	else if (UQuestlineNode_ClearBlocked* ClearBlockNode = Cast<UQuestlineNode_ClearBlocked>(UtilEdNode))
    	{
            UClearBlockedNode* Inst = NewObject<UClearBlockedNode>(PendingGraph);
    		Inst->TargetQuestTags = ClearBlockNode->TargetQuestTags;
    		Inst->AuthoredNodeGuid = ClearBlockNode->QuestGuid;
    		Instance = Inst;
    	}
    	else if (UQuestlineNode_DeactivateQuest* DeactivateNode = Cast<UQuestlineNode_DeactivateQuest>(UtilEdNode))
    	{
            UDeactivateQuestNode* Inst = NewObject<UDeactivateQuestNode>(PendingGraph);
    		Inst->TargetQuestTags = DeactivateNode->TargetQuestTags;
    		Inst->AuthoredNodeGuid = DeactivateNode->QuestGuid;
    		Instance = Inst;
    	}
        else if (UQuestlineNode_StartQuestline* StartNode = Cast<UQuestlineNode_StartQuestline>(UtilEdNode))
        {
            // "Direct from Entry" traversal - Knot reroute nodes are transparent. The cascade flows through
            // knots without gating, so Entry → Knot → Knot → ... → Start Questline is the same cycle as
            // Entry → Start Questline. Any non-knot upstream node would supply its own lifecycle guard on
            // the recursion attempt.
            bool bDirectFromEntry = false;
            TSet<const UEdGraphNode*> VisitedKnots;
            for (const UEdGraphPin* InputPin : UtilEdNode->Pins)
            {
                if (!InputPin || InputPin->Direction != EGPD_Input) continue;
                if (DoesPinReachEntryThroughKnots(InputPin, VisitedKnots))
                {
                    bDirectFromEntry = true;
                    break;
                }
            }

            if (bDirectFromEntry && !StartNode->Graph.IsNull() && RootGraph)
            {
                const FTopLevelAssetPath StartTargetPath = StartNode->Graph.ToSoftObjectPath().GetAssetPath();
                const FTopLevelAssetPath RootGraphPath = FSoftObjectPath(RootGraph).GetAssetPath();
                if (StartTargetPath == RootGraphPath)
                {
                    TSharedRef<FTokenizedMessage> Msg = FTokenizedMessage::Create(EMessageSeverity::Error);
                    Msg->AddToken(FTextToken::Create(FText::FromString(FString::Printf(
                        TEXT("[%s] Start Questline node is wired directly from Entry and targets the same questline - activation would cycle indefinitely. Insert a Step between Entry and this node, or point this Start Questline at a different questline."),
                        *TagPrefix))));
                    AddNodeNavigationToken(Msg, UtilEdNode);
                    Messages.Add(Msg);
                    bHasErrors = true;
                    NumErrors++;
                    UE_LOG(LogSimpleQuestCompiler, Error,
                        TEXT("QuestlineGraphCompiler: '%s' has a Start Questline node directly downstream of Entry targeting its own graph - would cycle at runtime."),
                        *RootGraph->GetName());
                    continue;  // Skip runtime instance creation - asset is in error state.
                }
            }

            UStartQuestlineNode* Inst = NewObject<UStartQuestlineNode>(PendingGraph);
            Inst->Graph = StartNode->Graph;
            Inst->Params = StartNode->Params;
            Inst->AuthoredNodeGuid = StartNode->QuestGuid;
            Instance = Inst;
        }
        else if (UQuestlineNode_PrereqGate* GateNode = Cast<UQuestlineNode_PrereqGate>(UtilEdNode))
        {
            UPrereqGateNode* Inst = NewObject<UPrereqGateNode>(PendingGraph);
            Inst->AuthoredNodeGuid = GateNode->QuestGuid;
            Instance = Inst;
        }
        else if (UQuestlineNode_AddFact* AddFactNode = Cast<UQuestlineNode_AddFact>(UtilEdNode))
        {
            UAddFactNode* Inst = NewObject<UAddFactNode>(PendingGraph);
        	Inst->Facts = AddFactNode->Facts;
        	Inst->BroadcastMode = AddFactNode->BroadcastMode;
        	Inst->AuthoredNodeGuid = AddFactNode->QuestGuid;
        	Instance = Inst;
        }
        else if (UQuestlineNode_RemoveFact* RemoveFactNode = Cast<UQuestlineNode_RemoveFact>(UtilEdNode))
        {
            URemoveFactNode* Inst = NewObject<URemoveFactNode>(PendingGraph);
        	Inst->Facts = RemoveFactNode->Facts;
        	Inst->BroadcastMode = RemoveFactNode->BroadcastMode;
        	Inst->AuthoredNodeGuid = RemoveFactNode->QuestGuid;
        	Instance = Inst;
        }
        else if (UQuestlineNode_ClearFact* ClearFactNode = Cast<UQuestlineNode_ClearFact>(UtilEdNode))
        {
            UClearFactNode* Inst = NewObject<UClearFactNode>(PendingGraph);
        	Inst->Facts = ClearFactNode->Facts;
        	Inst->bSuppressBroadcast = ClearFactNode->bSuppressBroadcast;
        	Inst->AuthoredNodeGuid = ClearFactNode->QuestGuid;
        	Instance = Inst;
        }

        else if (UQuestlineNode_Reward* RewardEdNode = Cast<UQuestlineNode_Reward>(UtilEdNode))
        {
            UQuestRewardNode* Inst = NewObject<UQuestRewardNode>(PendingGraph);
        	// Deep-copy each authored reward as a sub-object of the runtime node so every placement gets its own
        	// instances (per-placement isolation for future escrow state). A shallow assign would share the editor
        	// node's sub-objects. Null array slots are preserved as null and skipped at runtime.
        	Inst->Rewards.Reserve(RewardEdNode->Rewards.Num());

        	// REFERENCED SETS FIRST, in the order listed, then the inline rewards below. Stated on the authoring
        	// property too, because grant sequence is meaning rather than incidental.
        	// The sets are resolved HERE and never again: their contents are copied in, so the runtime holds one flat
        	// list and never sees the asset. That is what keeps the reward manifest and the advertisement walk unchanged.
        	FlattenRewardSets(RewardEdNode->RewardSets, Inst, TEXT("SetReward"), RewardEdNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString(), RewardEdNode, Inst->Rewards);

        	for (int32 RewardIndex = 0; RewardIndex < RewardEdNode->Rewards.Num(); ++RewardIndex)
        	{
        		// Named from the authored position rather than left to auto-numbering, which draws from a counter that keeps
        		// advancing and so renames every reward on every compile. Position is the right identity here: reordering
        		// authored rewards IS an edit, and should change the asset.
        		const TObjectPtr<UQuestRewardBase>& Authored = RewardEdNode->Rewards[RewardIndex];
        		Inst->Rewards.Add(Authored
					? DuplicateObject<UQuestRewardBase>(Authored, Inst, *FString::Printf(TEXT("Reward_%d"), RewardIndex))
					: nullptr);
        	}

        	// After the inline rewards rather than beside FlattenRewardSets: an authored reward node is exactly where a
        	// legacy reference sits, and those land in the array below the flattened sets.
        	WarnOnDeprecatedRewards(Inst->Rewards, RewardEdNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString(), RewardEdNode);

        	Inst->AuthoredNodeGuid = RewardEdNode->QuestGuid;
        	Instance = Inst;
        }

        if (!Instance) continue;

    	// Give utility nodes the same stable per-placement save identity content nodes get, so save/load can key their
    	// state - a prereq-deferred Prereq Gate has no contextual tag, so QuestContentGuid is its only handle.
    	Instance->QuestContentGuid = CombineGuids(CurrentOuterGuidChain, Instance->AuthoredNodeGuid);
    	
        // Utility nodes with a Prerequisites input pin get the same prereq expression compilation as content nodes.
        // PrereqGate is the first user; future utility nodes opt in by exposing a QuestPrerequisite-category PrereqIn pin.
        if (UEdGraphPin* PrereqPin = UtilEdNode->GetPinByRole(EQuestPinRole::PrereqIn))
        {
            if (PrereqPin->LinkedTo.Num() > 0)
            {
                Instance->PrerequisiteExpression = CompilePrerequisiteExpression(PrereqPin, TagPrefix, VisitedAssetPaths);
            }
        }

        const FName UtilKey = MakeUtilityKey(*Node, TagPrefix);
        OutUtilityEdNodes.Add(UtilEdNode);
        AllCompiledNodes.Add(UtilKey, Instance);
        AllCompiledEditorNodes.Add(UtilKey, Node);
    }
}

void FQuestlineGraphCompiler::CompileOutputWiring(
	const TArray<UQuestlineNode_ContentBase*>& ContentNodes,
	const TMap<UQuestlineNode_ContentBase*,
	UQuestNodeBase*>& NodeInstanceMap,
	const FString& TagPrefix,
	const TMap<FName, TArray<FQuestBoundaryCompletion>>& BoundaryCompletionsByPath,
	TArray<FString>& VisitedAssetPaths)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FQuestlineGraphCompiler_CompileOutputWiring);

	for (UQuestlineNode_ContentBase* ContentNode : ContentNodes)
	{
		UQuestNodeBase* Instance = NodeInstanceMap.FindRef(ContentNode);
		if (!Instance) continue;

		// Prereq compilation runs for ALL content nodes, including LinkedQuestlines. Without this, prereqs
		// wired to a LinkedQuestline node's PrereqIn pin are silently dropped - the runtime instance is left
		// with a default-constructed PrerequisiteExpression that IsAlways() returns true for, and the
		// gating check in QuestManagerSubsystem short-circuits. Lifted above the LinkedQuestline skip below
		// (which exists to bypass output-wiring logic that depends on the node's own title formula -
		// LinkedQuestlines compute their label from the linked asset instead).
		if (UEdGraphPin* PrereqPin = ContentNode->GetPinByRole(EQuestPinRole::PrereqIn))
		{
			if (PrereqPin->LinkedTo.Num() > 0)
			{
				Instance->PrerequisiteExpression = CompilePrerequisiteExpression(PrereqPin, TagPrefix, VisitedAssetPaths);
			}
		}

		// Output wiring runs for ALL content nodes including LinkedQuestlines. The wrapper's NextNodesByPath /
		// NextNodesOnAnyOutcome populated here drive ChainToNextNodes when FireWrapperBoundaryCompletion fires
		// the wrapper post-inner-cascade - without these, downstream nodes wired to the Linked-Questline's
		// outcome pins in the parent graph never activate. The earlier ComputeInnerBoundaryMaps call in
		// CompileNodeRegistration's LinkedQuestline branch builds the boundary-completion map for the INNER
		// graph's compile context (used by inner Steps to populate their BoundaryCompletionsOnForward) - that's
		// orthogonal to this loop, which builds the LinkedQuestline NodeInstance's own outer-graph routing.

		Instance->NextNodesByPath.Empty();
        Instance->NextNodesOnAnyOutcome.Empty();
		Instance->BoundaryCompletionsOnAnyOutcome.Empty();
        Instance->NextNodesOnDeactivation.Empty();
        Instance->NextNodesToDeactivateOnDeactivation.Empty();
		Instance->NextNodesToDeactivateByPath.Empty();
		Instance->NextNodesToDeactivateOnAnyOutcome.Empty();
		
		// Source tag for this content node, reconstructed from the compile-time label formula. LinkedQuestlines
		// are already `continue`d past at the top of this loop, so GetNodeTitle-based labeling is the right choice for
		// everything that reaches here (Quest, Step, etc.).
    	const FName SourceTag = MakeNodeTagName(TagPrefix, SanitizeTagSegment(ContentNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString()));
    	
        // Route each output pin into the correct runtime routing set
        for (UEdGraphPin* Pin : ContentNode->Pins)
        {
            if (Pin->Direction != EGPD_Output) continue;
            if (Pin->bOrphanedPin) continue; 

            // Deactivated pin: split routing by destination pin category
            if (Pin->PinType.PinCategory == TEXT("QuestDeactivated"))
            {
                TArray<FName> ActivateTags, DeactivateTags;
                ResolveDeactivatedPinToTags(Pin, TagPrefix, VisitedAssetPaths, ActivateTags, DeactivateTags);
                for (const FName& Tag : ActivateTags)  Instance->NextNodesOnDeactivation.Add(Tag);
                for (const FName& Tag : DeactivateTags) Instance->NextNodesToDeactivateOnDeactivation.Add(Tag);
                continue;
            }

        	TArray<FName> ResolvedTags;
        	TArray<FName> ResolvedDeactivateTags;
        	TArray<FQuestBoundaryCompletion> ResolvedBoundaryCompletions;
			TMap<FName, TArray<TWeakObjectPtr<const UEdGraphNode>>> VisitedExitsByPath;
			const auto ResolvedGraphs = ResolveCompilePin(Pin, TagPrefix, BoundaryCompletionsByPath, VisitedAssetPaths,
				ResolvedTags, ResolvedBoundaryCompletions, &VisitedExitsByPath, ResolvedDeactivateTags);

        	// Duplicate-path-routing check: one outcome pin reaching multiple distinct Outcome terminals that share
        	// a path identity is almost always an authoring mistake. The compiler accepts the union of their destinations
        	// (each Exit's BoundaryTags are independently merged into ResolvedTags), but the authoring intent is
        	// ambiguous - each path should route through exactly one terminal.
        	for (const auto& Pair : VisitedExitsByPath)
        	{
        		if (Pair.Value.Num() > 1)
        		{
        			EmitDuplicateOutcomeRoutingWarning(ContentNode, Pin, Pair.Key, Pair.Value, TagPrefix);
        		}
        	}
        	
        	// Allow boundary completions and graph-exit attributions through even when no Activate destinations
        	// resolved. Common when the LinkedQuestline's outer-side outcome pin only feeds a prereq expression
        	// (no QuestActivation wire), and for the outermost root-asset Exit case where the chain has no
        	// downstream destinations at all but still needs the asset-resolution publish to fire.
        	if (ResolvedTags.IsEmpty() && ResolvedBoundaryCompletions.IsEmpty() && ResolvedGraphs.IsEmpty() && ResolvedDeactivateTags.IsEmpty()) continue;
        	
        	if (Pin->PinType.PinCategory == TEXT("QuestOutcome"))
        	{
        		// PinName is the path identity. No FGameplayTag round-trip needed, the FName is the routing key.
        		FQuestPathNodeList& List = Instance->NextNodesByPath.FindOrAdd(Pin->PinName);
        		for (const FName& Tag : ResolvedTags)
        		{
        			List.NodeTags.AddUnique(Tag);
        		}
        		// Append the boundary completions accumulated by the walk into this path's parallel array.
        		// Cascade order (innermost-first) is preserved by ResolvePinToTags's accumulation pattern, so
        		// ChainToNextNodes fires nested boundaries in the correct semantic order at runtime.
        		for (const FQuestBoundaryCompletion& BC : ResolvedBoundaryCompletions)
        		{
        			List.BoundaryCompletions.AddUnique(BC);
        		}
        		// Parallel append for graph-resolution attributions - each entry causes ChainToNextNodes to
        		// publish a resolution on that asset's identity tag (with the Exit's authored OutcomeTag),
        		// inner-first before BoundaryCompletions fire.
				if (!ResolvedGraphs.IsEmpty())
				{
					auto& Route = GraphExitRoutes.FindOrAdd(SourceTag).ByPath.FindOrAdd(Pin->PinName);
					for (const FNamedGraphResolution& Resolution : ResolvedGraphs) Route.AddUnique(Resolution);
				}
        		// Record per-destination direct reach for (source, specific-path).
        		const FSourcePathKey Key{ SourceTag, Pin->PinName };
        		for (const FName& Tag : ResolvedTags)
        		{
        			DirectReachesByDest.FindOrAdd(Tag).Add(Key);
        		}

        		if (!ResolvedDeactivateTags.IsEmpty())
        		{
        			FQuestNodeTagList& DeactivateList = Instance->NextNodesToDeactivateByPath.FindOrAdd(Pin->PinName);
        			for (const FName& Tag : ResolvedDeactivateTags)
        			{
        				DeactivateList.NodeTags.AddUnique(Tag);
        			}
        		}
        	}
        	else if (UQuestlineNodeBase::GetPinRoleOf(Pin) == EQuestPinRole::AnyOutcomeOut)
        	{
        		for (const FName& Tag : ResolvedTags)
        		{
        			Instance->NextNodesOnAnyOutcome.AddUnique(Tag);
        		}
        		// Same pattern for the Any-Outcome path's boundary completions array on the instance.
        		for (const FQuestBoundaryCompletion& BC : ResolvedBoundaryCompletions)
        		{
        			Instance->BoundaryCompletionsOnAnyOutcome.AddUnique(BC);
        		}
        		// Parallel append for Any-Outcome graph-resolution attributions.
				if (!ResolvedGraphs.IsEmpty())
				{
					auto& Route = GraphExitRoutes.FindOrAdd(SourceTag).AnyOutcome;
					for (const FNamedGraphResolution& Resolution : ResolvedGraphs) Route.AddUnique(Resolution);
				}

        		for (const FName& Tag : ResolvedDeactivateTags)
        		{
        			Instance->NextNodesToDeactivateOnAnyOutcome.Add(Tag);
        		}
        		// Record per-destination direct reach for (source, any-path). NAME_None encodes "any path from
        		// this source" - collision test absorbs specific-path keys from the same source.
        		const FSourcePathKey Key{ SourceTag, NAME_None };
        		for (const FName& Tag : ResolvedTags) DirectReachesByDest.FindOrAdd(Tag).Add(Key);
        	}        	
        }

		// Entry Deactivated pin: merge an inner graph's Entry-node deactivation routing onto THIS instance. Runs for
		// both boundary kinds that have a runtime instance - an inline Quest container and a LinkedQuestline
		// placement. A top-level graph has no instance at its identity tag; its Entry routing is filed on the asset
		// instead (see UQuestlineGraph::EntryDeactivated*Tags).
		{
			TArray<FName> ActivateTags, DeactivateTags;

			if (UQuestlineNode_Quest* QuestEdNode = Cast<UQuestlineNode_Quest>(ContentNode))
			{
				const FString InnerPrefix = TagPrefix + TEXT(".") + SanitizeTagSegment(ContentNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString());
				MergeEntryDeactivatedRouting(QuestEdNode->GetInnerGraph(), InnerPrefix, VisitedAssetPaths, ActivateTags, DeactivateTags);
			}
			else if (UQuestlineNode_LinkedQuestline* LinkedEdNode = Cast<UQuestlineNode_LinkedQuestline>(ContentNode))
			{
				// LinkedQuestline's tag segment comes from NodeLabel, not GetNodeTitle - the title is the referenced
				// asset's name, which multiple placements share. Same rule the label formula uses at registration.
				const FString InnerPrefix = TagPrefix + TEXT(".") + SanitizeTagSegment(ContentNode->NodeLabel.ToString());
				if (const UQuestlineGraph* LinkedAsset = LinkedEdNode->LinkedGraph.LoadSynchronous())
				{
					MergeEntryDeactivatedRouting(LinkedAsset->QuestlineEdGraph, InnerPrefix, VisitedAssetPaths, ActivateTags, DeactivateTags);
				}
			}

			for (const FName& Tag : ActivateTags)   Instance->NextNodesOnDeactivation.Add(Tag);
			for (const FName& Tag : DeactivateTags) Instance->NextNodesToDeactivateOnDeactivation.Add(Tag);
		}
        
        // Mark nodes whose output chain reaches an exit - they complete their parent graph
        {
            auto CheckExit = [this](UEdGraphPin* Pin) -> bool
            {
                TSet<const UEdGraphNode*> V;
                return (*TraversalPolicy).HasDownstreamExit(Pin, V);
            };
            bool bCompletesParent = false;
            for (UEdGraphPin* Pin : ContentNode->Pins)
            {
                if (Pin->Direction == EGPD_Output && !Pin->bOrphanedPin && CheckExit(Pin))
                {
                    bCompletesParent = true;
                    break;
                }
            }
            Instance->bCompletesParentGraph = bCompletesParent;
        }
    }
}

TArray<FName> FQuestlineGraphCompiler::ResolveEntryTags(
	UEdGraph* Graph,
	const FString& TagPrefix,
	const TMap<FName, TArray<FQuestBoundaryCompletion>>& BoundaryCompletionsByPath,
	TArray<FString>& VisitedAssetPaths,
	TMap <FName, FQuestEntryRouteList>* OutEntryTagsByPath)
{
	TArray<FName> EntryTags;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		UQuestlineNode_Entry* EntryNode = Cast<UQuestlineNode_Entry>(Node);
		if (!EntryNode) continue;
		if (!EntryNode->HasConsistentSignalPinOwners())
		{
			AddError(FString::Printf(TEXT("[%s] Entry has a persistent pin claimed by different incoming signals."), *TagPrefix), EntryNode);
			continue;
		}


		for (const UEdGraphPin* Pin : EntryNode->Pins)
		{
			if (!Pin || !Pin->bOrphanedPin || Pin->LinkedTo.IsEmpty() || Pin->PinType.PinCategory != TEXT("QuestOutcome")) continue;
			AddWarning(FString::Printf(TEXT("[%s] Entry output '%s' has a stale wire. Reconnect it to the intended active output or remove the wire."),
				*TagPrefix, *EntryNode->GetPinDisplayName(Pin).ToString()), EntryNode);
		}

		TArray<FQuestBoundaryCompletion> UnusedBoundaryCompletions;

		
		// Non-outcome output pins (Entered sentinel, Deactivated) produce unconditional entry tags. No per-path or per-source
		// routing, just "fire when this graph enters regardless of context."
		for (UEdGraphPin* Pin : Node->Pins)
		{
		    if (Pin->Direction != EGPD_Output) continue;
		    if (Pin->bOrphanedPin) continue;
			if (Pin->PinType.PinCategory == TEXT("QuestOutcome")) continue;

			// Deactivated is a routing SOURCE, not an entry route: it means "when this boundary ends," and every
			// destination hanging off it - activate or deactivate alike - belongs to that event rather than to entry.
			// Letting the pin through here would compile "X when this boundary ends" into "X on entry," whichever
			// kind of destination it is. MergeEntryDeactivatedRouting handles it, splitting destinations the way a
			// content node's own Deactivated pin is split.
			if (Pin->PinType.PinCategory == TEXT("QuestDeactivated")) continue;
			
		    TArray<FName> PinDests;
		    ResolvePinToTags(Pin, TagPrefix, BoundaryCompletionsByPath, VisitedAssetPaths, PinDests, UnusedBoundaryCompletions,
				nullptr, nullptr, &EntryDeactivationsByScope.FindOrAdd(TagPrefix));
		    EntryTags.Append(PinDests);

		    
		    // The Entered pin represents "any parent source that activates this Entry's containing boundary." Semantically
		    // source-abstracted - symmetric to content-node AnyOutcome which is outcome-abstracted. Enumerate each parent source
		    // reaching this graph's boundary and record (sourceTag, outcomeTag) to destTag as a direct reach. ParallelPathKeysCollide
		    // handles AnyOutcome absorption on each enumerated source. Filter by VisitedAssetPaths so AR-scan results from outside
		    // the current compile tree (unrelated top-level assets that happen to link this graph) don't contaminate the analysis.
			if (UQuestlineNodeBase::GetPinRoleOf(Pin) == EQuestPinRole::AnyOutcomeOut && PinDests.Num() > 0)
		    {
		        TSet<FQuestEffectiveSource> ReachingSources;
		        const auto& GraphTraversalPolicy = (*TraversalPolicy);
		        GraphTraversalPolicy.CollectEntryReachingSources(Graph, ReachingSources);

		        for (const FQuestEffectiveSource& Source : ReachingSources)
		        {
		            if (!Source.Pin) continue;

		            const FString SourceAssetPath = Source.Asset ? Source.Asset->GetPathName() : FString();
		            if (!VisitedAssetPaths.Contains(SourceAssetPath)) continue;

		            const UQuestlineNode_ContentBase* SourceContent = Cast<UQuestlineNode_ContentBase>(Source.Pin->GetOwningNode());
		            if (!SourceContent) continue;

		        	const FName SourceTag = ComputeCompiledTagForContentNode(SourceContent, Source.Asset);
		        	if (SourceTag.IsNone()) continue;

		        	// Source.Pin->PinName is the path identity for QuestOutcome pins (registered tag's full FName for
		        	// static placements). For Any-Outcome pins we leave PathIdentity = NAME_None to encode
		        	// "any path from this source". Absorption handled by the collision test.
		        	FName PathIdentity = NAME_None;
		        	if (Source.Pin->PinType.PinCategory == TEXT("QuestOutcome"))
		        	{
		        		PathIdentity = Source.Pin->PinName;
		        	}

		        	const FSourcePathKey Key{ SourceTag, PathIdentity };
		        	for (const FName& DestTag : PinDests)
		        	{
		        		DirectReachesByDest.FindOrAdd(DestTag).Add(Key);
		        	}
		        }
		    }
		}
		
		// Per-spec routing for QuestOutcome pins. Iterate IncomingSignals directly - pin names are disambiguated and not
		// parseable as gameplay tags. Each exposed spec produces one FQuestEntryDestination per resolved downstream tag, each
		// tagged with the compiled ContextualTag of the source content node as SourceFilter.
		if (OutEntryTagsByPath)
		{
			const UQuestlineGraph* ChildAsset = FQuestlineGraphTraversalPolicy::ResolveContainingAsset(Graph);
			for (const FIncomingSignalPinSpec& Spec : EntryNode->IncomingSignals)
			{
				if (!Spec.bExposed) continue;
				if (!Spec.SourceNodeGuid.IsValid())
				{
					AddWarning(FString::Printf(TEXT("[%s] Entry has unqualified incoming-signal spec (outcome '%s') - skipped. Re-run Import."),
						*TagPrefix,
						Spec.Outcome.IsValid() ? *Spec.Outcome.ToString() : TEXT("any")),
						EntryNode);
					continue;
				}

				UEdGraphPin* SpecPin = EntryNode->FindActiveOutcomePin(Spec);
				if (!SpecPin)
				{
					AddWarning(FString::Printf(TEXT("[%s] Entry spec (outcome '%s', source '%s') has no active pin - skipped."),
						*TagPrefix,
						Spec.Outcome.IsValid() ? *Spec.Outcome.ToString() : TEXT("any"),
						*Spec.CachedSourceLabel),
						EntryNode);
					continue;
				}

				const FName SourceFilter = ResolveSourceFilterTag(Spec, ChildAsset);
				if (SourceFilter.IsNone())
				{
					AddWarning(FString::Printf(TEXT("[%s] Entry spec (outcome '%s', source GUID %s) has unresolvable source - skipped. Re-run Import to refresh, or verify the parent asset is accessible."),
						*TagPrefix,
						Spec.Outcome.IsValid() ? *Spec.Outcome.ToString() : TEXT("any"),
						*Spec.SourceNodeGuid.ToString()),
						EntryNode);
					continue;
				}

				TArray<FName> DestTags;
				TArray<FName> DeactivateTags;
				ResolvePinToTags(SpecPin, TagPrefix, BoundaryCompletionsByPath, VisitedAssetPaths, DestTags,
					UnusedBoundaryCompletions, nullptr, nullptr, &DeactivateTags);

				// Bucket key: specific outcome for specific specs, FGameplayTag() (invalid) for any-outcome specs. The runtime looks
				// up both the specific bucket (for matching IncomingOutcomeTag) and the invalid bucket (for source-only matches)
				// when activating entry destinations.
				FQuestEntryRouteList& RouteList = OutEntryTagsByPath->FindOrAdd(Spec.Outcome.GetTagName());
				for (const FName Target : DeactivateTags)
				{
					FQuestEntryDestination& Dest = RouteList.Destinations.AddDefaulted_GetRef();
					Dest.DestTag = Target;
					Dest.SourceFilter = SourceFilter;
					Dest.bDeactivate = true;
				}
				for (const FName& DestTag : DestTags)
				{
					FQuestEntryDestination Dest;
					Dest.DestTag = DestTag;
					Dest.SourceFilter = SourceFilter;
					RouteList.Destinations.Add(Dest);

					// Entry source-qualified routing is a direct signal flow at runtime - the compiled source tag (SourceFilter)
					// delivers Spec.Outcome to DestTag without any group dispatch. Record alongside content-outcome-pin direct reaches so
					// cross-asset parallel-path collisions are detectable at analysis time. Spec.Outcome may be invalid for any-outcome-
					// from-source specs; the collision test absorbs that via ParallelPathKeysCollide.
					DirectReachesByDest.FindOrAdd(DestTag).Add(FSourcePathKey{ SourceFilter, Spec.Outcome.GetTagName() });
				}
			}
		}
		break;
	}
	return EntryTags;
}

void FQuestlineGraphCompiler::DetectAndRecordTagRenames(UQuestlineGraph* InGraph, const TMap<FGuid, FName>& OldTagsByGuid)
{
    for (const auto& [TagName, NodeInstance] : InGraph->CompiledNodes)
    {
        if (!NodeInstance || !NodeInstance->GetQuestGuid().IsValid()) continue;
        if (const FName* OldTag = OldTagsByGuid.Find(NodeInstance->GetQuestGuid()))
        {
            if (*OldTag != TagName)
            {
                DetectedTagRenames.Add(*OldTag, TagName);
            }
        }
    }

    if (DetectedTagRenames.Num() == 0) return;

	// No persistent ledger: the redirects written from DetectedTagRenames are what actually carries a rename to
	// content that isn't loaded, and they heal on deserialize. A second record of the same renames was kept here for
	// years without a reader, and its stored OLD names are indistinguishable from live ones to anything scanning
	// packages - which is precisely what blocks a spent redirect from ever being provably retirable.
	UE_LOG(LogSimpleQuestCompiler, Display, TEXT("Compiler: %d tag rename(s) detected"), DetectedTagRenames.Num());
	
	// Per-rename detail - walks the new CompiledNodes to recover the GUID and DisplayName of each renamed node so the
	// Output Log identifies exactly which node is drifting. Intended for diagnosing stale or persistent renames where
	// the same tag flips every compile without a designer-visible reason.
	for (const auto& [OldTag, NewTag] : DetectedTagRenames)
	{
		FGuid OffendingGuid;
		FText OffendingDisplayName;
		if (TObjectPtr<UQuestNodeBase>* Found = InGraph->CompiledNodes.Find(NewTag))
		{
			if (UQuestNodeBase* Node = *Found)
			{
				OffendingGuid = Node->GetQuestGuid();
				OffendingDisplayName = Node->GetNodeInfo().DisplayName;
			}
		}
		UE_LOG(LogSimpleQuestCompiler, Display, TEXT("  rename: '%s' -> '%s' (node '%s', GUID %s)"),
			*OldTag.ToString(),
			*NewTag.ToString(),
			*OffendingDisplayName.ToString(),
			*OffendingGuid.ToString(EGuidFormats::Digits));
	}
}


// -------------------------------------------------------------------------------------------------
// ResolvePinToTags - the node traversal engine
// -------------------------------------------------------------------------------------------------

TArray<FQuestlineGraphCompiler::FNamedGraphResolution> FQuestlineGraphCompiler::ResolveCompilePin(
	UEdGraphPin* Pin, const FString& TagPrefix,
	const TMap<FName, TArray<FQuestBoundaryCompletion>>& BoundaryCompletionsByPath,
	TArray<FString>& VisitedAssetPaths,
	TArray<FName>& OutTags, TArray<FQuestBoundaryCompletion>& OutBoundaries,
	TMap<FName, TArray<TWeakObjectPtr<const UEdGraphNode>>>* OutVisitedExits,
	TArray<FName>& OutDeactivations)
{
	TArray<FNamedGraphResolution> Exits;
	TArray<FQuestGraphResolution> RegisteredExits;
	ResolvePinToTags(Pin, TagPrefix, BoundaryCompletionsByPath, VisitedAssetPaths, OutTags, OutBoundaries,
		OutVisitedExits, &RegisteredExits, &OutDeactivations);
	// Keep the protected virtual hook's typed output for custom compilers. Both paths now validate by name.
	for (const FQuestGraphResolution& Exit : RegisteredExits) Exits.AddUnique({Exit.GraphTag.GetTagName(), Exit.OutcomeTag, Exit.PlacementTagName});
	return Exits;
}

void FQuestlineGraphCompiler::ResolvePinToTags(
	UEdGraphPin* FromPin,
	const FString& TagPrefix,
	const TMap<FName, TArray<FQuestBoundaryCompletion>>& BoundaryCompletionsByPath,
	TArray<FString>& VisitedAssetPaths,
	TArray<FName>& OutTags,
	TArray <FQuestBoundaryCompletion>& OutBoundaryCompletions,
	TMap<FName, TArray<TWeakObjectPtr<const UEdGraphNode>>>* OutVisitedExitsByPath,
	TArray<FQuestGraphResolution>* OutResolvedGraphs, 
	TArray<FName>* OutDeactivateTags)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FQuestlineGraphCompiler_ResolvePinToTags);
	
    for (UEdGraphPin* LinkedPin : FromPin->LinkedTo)
    {
        if (!LinkedPin || LinkedPin->bOrphanedPin) continue;
        UEdGraphNode* Node = LinkedPin->GetOwningNode();

        // Knot: pass through to the other side
        if (UQuestlineNode_Knot* Knot = Cast<UQuestlineNode_Knot>(Node))
        {
            if (UEdGraphPin* KnotOut = Knot->FindPin(TEXT("KnotOut"), EGPD_Output); KnotOut && !KnotOut->bOrphanedPin)
            {
                ResolvePinToTags(KnotOut, TagPrefix, BoundaryCompletionsByPath, VisitedAssetPaths, OutTags, OutBoundaryCompletions, OutVisitedExitsByPath, OutResolvedGraphs, OutDeactivateTags);
            }
        }

    	// Exit nodes accumulate boundary completions only. The wrapper's authored downstream
    	// destinations are activated at runtime via FireWrapperBoundaryCompletion, which fires
    	// the wrapper's own ChainToNextNodes when the chain crosses its boundary. Injecting
    	// those destinations into OutTags here too would double-fire every chain that crosses
    	// a wrapper boundary into a destination the wrapper also wires to - most visibly,
    	// loop-back wires fire once per nesting level instead of once per chain.
        else if (const UQuestlineNode_Exit* ExitNode = Cast<UQuestlineNode_Exit>(Node))
        {
        	if (OutVisitedExitsByPath && ExitNode->OutcomeTag.IsValid())
        	{
        		OutVisitedExitsByPath->FindOrAdd(ExitNode->OutcomeTag.GetTagName()).AddUnique(ExitNode);
        	}

        	if (!ExitNode->OutcomeTag.IsValid())
        	{
        		AddWarning(FString::Printf(TEXT("[%s] An exit node has no OutcomeTag set."), *TagPrefix), ExitNode);
        	}

        	// Asset-root-scope Exit detection: when the Exit's owning UEdGraph is the current asset's own
        	// QuestlineEdGraph (not a Quest container's inner graph), this is a terminus for the current
        	// questline asset. Record the asset's identity tag so ChainToNextNodes publishes a graph-scope
        	// resolution at runtime. Quest container Exits are skipped - the container's own resolution
        	// publish (FQuestEndedEvent on the container node) already covers that case.
			if (OutResolvedGraphs && !CurrentAssetIdentityName.IsNone())
        	{
        		const UEdGraph* OwningGraph = ExitNode->GetGraph();
        		const UQuestlineGraph* OwningAsset = OwningGraph ? Cast<UQuestlineGraph>(OwningGraph->GetOuter()) : nullptr;
        		if (OwningAsset && OwningGraph == OwningAsset->QuestlineEdGraph && ExitNode->OutcomeTag.IsValid())
        		{
        			// The questline resolves with the Exit's authored OutcomeTag - distinct from any cascading path
        			// outcome that led to this Exit. AddUnique on the {GraphTag, OutcomeTag} pair so multiple paths
        			// through the same Exit produce a single attribution; multiple Exits with distinct OutcomeTags
        			// on the same path produce distinct attributions.
				FGameplayTag Identity = FGameplayTag::RequestGameplayTag(CurrentAssetIdentityName, false);
				if (!Identity.IsValid())
				{
					// UE preserves unregistered serialized tag names. Provide the typed value to the
					// existing virtual hook while keeping the candidate out of the tag registry.
					UGameplayTagsManager::Get().ImportSingleGameplayTag(Identity, CurrentAssetIdentityName, true);
				}
				if (Identity.GetTagName() == CurrentAssetIdentityName)
				{
					OutResolvedGraphs->AddUnique({Identity, ExitNode->OutcomeTag, FQuestTagComposer::MakeIdentityTag(TagPrefix, {})});
				}
				else
				{
					AddError(FString::Printf(TEXT("Cannot resolve the authored questline identity '%s'."), *CurrentAssetIdentityName.ToString()), ExitNode);
				}
		}

        	}

        	// Accumulate the IMMEDIATE wrapper's boundary completion only - bucket[0] is the Exit's own
        	// wrapper (insert-at-front discipline maintained by ComputeInnerBoundaryMaps). Outer-cascade
        	// entries (bucket[1..N]) are picked up by THAT outer wrapper's own pin-walk at compile time
        	// and become its NextNodesByPath BCs; the wrapper-to-wrapper chain at runtime fires them in
        	// innermost-first order. Pulling the entire bucket here would double-cascade - every wrapper
        	// would fire once via the inner chain AND once via the inner Step's direct BC entry.
        	if (const TArray<FQuestBoundaryCompletion>* BoundaryCompletions = BoundaryCompletionsByPath.Find(ExitNode->OutcomeTag.GetTagName()))
        	{
        		if (!BoundaryCompletions->IsEmpty())
        		{
        			OutBoundaryCompletions.AddUnique((*BoundaryCompletions)[0]);
        		}
        	}
        	else if (const TArray<FQuestBoundaryCompletion>* AnyBoundaryCompletions = BoundaryCompletionsByPath.Find(NAME_None))
        	{
        		if (!AnyBoundaryCompletions->IsEmpty())
        		{
        			OutBoundaryCompletions.AddUnique((*AnyBoundaryCompletions)[0]);
        		}
        	}
        }

        // Quest or Step: return the tag assigned during Pass 1
        else if (UQuestlineNode_ContentBase* ContentNode = Cast<UQuestlineNode_ContentBase>(Node))
        {
        	// Prerequisite inputs have their own compile pass and are never routed here. Activate AND Deactivate
        	// inputs both are: an outcome pin dropped on a Deactivate pin means "when this resolves, stop that node,"
        	// which used to fall through this guard and be silently discarded.
        	const FName DestCat = LinkedPin->PinType.PinCategory;
        	if (DestCat != TEXT("QuestActivation") && DestCat != TEXT("QuestDeactivate"))
        		continue;

        	const FString Label = SanitizeTagSegment(ContentNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString());
        	if (!Label.IsEmpty())
        	{
        		const FName TagName = MakeNodeTagName(TagPrefix, Label);
        		if (!TagName.IsNone())
        		{
        			if (DestCat == TEXT("QuestDeactivate"))
        			{
        				if (OutDeactivateTags) OutDeactivateTags->AddUnique(TagName);
        			}
        			else
        			{
        				OutTags.AddUnique(TagName);
        			}
        		}
        	}
        }
        
        // Utility node: return its GUID-based key so the caller can route into NextNodesOnForward
        else if (LinkedPin->PinType.PinCategory == TEXT("QuestActivation"))
        {
            const FName UtilKey = FindCompiledUtilityKey(*Node, TagPrefix);
            if (!UtilKey.IsNone()) OutTags.AddUnique(UtilKey);
        }
    }
}



// -------------------------------------------------------------------------------------------------
// Helpers
// -------------------------------------------------------------------------------------------------

FString FQuestlineGraphCompiler::SanitizeTagSegment(const FString& InLabel) const
{
    return FSimpleQuestEditorUtilities::SanitizeQuestlineTagSegment(InLabel);
}

FName FQuestlineGraphCompiler::MakeUtilityKey(const UEdGraphNode& Node, const FString& TagPrefix, EFindName FindType)
{
	return FName(*FString::Printf(TEXT("Util_%s__%s"), *Node.NodeGuid.ToString(), *TagPrefix), FindType);
}

FName FQuestlineGraphCompiler::FindCompiledUtilityKey(const UEdGraphNode& Node, const FString& TagPrefix) const
{
	// Linked placements share the authored node. Use the same placement prefix as registration.
	const FName Key = MakeUtilityKey(Node, TagPrefix, FNAME_Find);
	return AllCompiledEditorNodes.FindRef(Key) == &Node ? Key : NAME_None;
}

FName FQuestlineGraphCompiler::MakeNodeTagName(const FString& TagPrefix, const FString& SanitizedLabel) const
{
    return FQuestTagComposer::MakeIdentityTag(TagPrefix, { SanitizedLabel });
}

void FQuestlineGraphCompiler::AddError(const FString& Message, const UEdGraphNode* Node)
{
    bHasErrors = true;
    NumErrors++;
    TSharedRef<FTokenizedMessage> Msg = FTokenizedMessage::Create(EMessageSeverity::Error, FText::FromString(Message));
    if (Node) AddNodeNavigationToken(Msg, Node);
    Messages.Add(Msg);
    UE_LOG(LogSimpleQuestCompiler, Error, TEXT("QuestlineGraphCompiler: %s"), *Message);
}

void FQuestlineGraphCompiler::AddWarning(const FString& Message, const UEdGraphNode* Node, const UObject* Asset)
{
	NumWarnings++;
	TSharedRef<FTokenizedMessage> Msg = FTokenizedMessage::Create(EMessageSeverity::Warning, FText::FromString(Message));
	// A node is the more precise target when there is one; the asset is what is left when the data does not live on a node.
	if (Node) AddNodeNavigationToken(Msg, Node);
	else if (Asset) AddAssetNavigationToken(Msg, Asset);
    Messages.Add(Msg);
    UE_LOG(LogSimpleQuestCompiler, Warning, TEXT("QuestlineGraphCompiler: %s"), *Message);
}

void FQuestlineGraphCompiler::RegisterCompiledTags(UQuestlineGraph* InGraph)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FQuestlineGraphCompiler_RegisterCompiledTags);

	// A transient graph has no persistent identity, so its tags must not reach the project's compiled tag config: the
	// registry is keyed by package name, and every transient graph shares /Engine/Transient. Compiling a scratch graph -
	// an import preview, a tooling fixture, a test - would otherwise write tags into a tracked config that nothing can
	// later attribute or clean up, since the "asset" they came from never existed on disk.
	UPackage* Package = InGraph ? InGraph->GetPackage() : nullptr;
	if (!Package || Package->HasAnyFlags(RF_Transient) || Package == GetTransientPackage()) return;

	ISimpleQuestEditorModule::Get().RegisterCompiledTags(
		Package->GetName(),
		InGraph->CompiledQuestTags);
}

void FQuestlineGraphCompiler::CollectTransitiveParentSources(UEdGraph* InGraph, const TArray<FString>& VisitedAssetPaths, TSet<FSourcePathKey>& OutKeys,	TSet<UEdGraph*>& VisitedGraphs)
{
	if (!InGraph || VisitedGraphs.Contains(InGraph)) return;
	VisitedGraphs.Add(InGraph);

	TSet<FQuestEffectiveSource> LocalSources;
	(*TraversalPolicy).CollectEntryReachingSources(InGraph, LocalSources);

	for (const FQuestEffectiveSource& Source : LocalSources)
	{
		if (!Source.Pin) continue;

		const FString SourceAssetPath = Source.Asset ? Source.Asset->GetPathName() : FString();
		if (!VisitedAssetPaths.Contains(SourceAssetPath)) continue;

		UEdGraphNode* SourceNode = Source.Pin->GetOwningNode();

		// Case A: source is a content-node outcome pin (or Any Outcome). Concrete terminal - record the compiled source tag
		// and outcome, stop walking this branch.
		if (const UQuestlineNode_ContentBase* SourceContent = Cast<UQuestlineNode_ContentBase>(SourceNode))
		{
			const FName SourceTag = ComputeCompiledTagForContentNode(SourceContent, Source.Asset);
			if (SourceTag.IsNone()) continue;

			// Source.Pin->PinName is the path identity for QuestOutcome pins; NAME_None for Any-Outcome
			// (parent's "any path" - absorption handles it).
			const FName PathIdentity = (Source.Pin->PinType.PinCategory == TEXT("QuestOutcome"))
				? Source.Pin->PinName
				: NAME_None;

			OutKeys.Add(FSourcePathKey{ SourceTag, PathIdentity });
			continue;
		}

		// Case B: source is an Entry pin, transitive continuation.
		if (const UQuestlineNode_Entry* EntryNode = Cast<UQuestlineNode_Entry>(SourceNode))
		{
			// B1: Entered sentinel - climb to this Entry's graph and gather its parent sources recursively.
			if (UQuestlineNodeBase::GetPinRoleOf(Source.Pin) == EQuestPinRole::AnyOutcomeOut)
			{
				CollectTransitiveParentSources(EntryNode->GetGraph(), VisitedAssetPaths, OutKeys, VisitedGraphs);
				continue;
			}

			// A qualified pin already identifies its original content source; no recursion is needed.
			if (const FIncomingSignalPinSpec* Spec = EntryNode->FindExposedSignal(*Source.Pin))
			{
				const FName SourceTag = ResolveSourceFilterTag(*Spec, Source.Asset);
				if (!SourceTag.IsNone()) OutKeys.Add(FSourcePathKey{SourceTag, Spec->Outcome.GetTagName()});
			}
			continue;
		}

		// Utility/prereq/other nodes as Entry-reaching sources shouldn't occur; if they do, we ignore them.
	}
}

FName FQuestlineGraphCompiler::ComputeCompiledTagForContentNode(const UQuestlineNode_ContentBase* SourceNode, const UQuestlineGraph* ContainingAsset) const
{
	if (!SourceNode || !ContainingAsset) return NAME_None;

	// Walk up the Outer chain collecting sanitized labels. A content node either lives directly in the top-level asset graph
	// or is nested inside one or more Quest node inner graphs. Each level contributes its label to the compiled tag path.
	TArray<FString> LabelsTopDown;
	const UEdGraphNode* Cursor = SourceNode;
	while (Cursor)
	{
		const UQuestlineNode_ContentBase* CursorContent = Cast<UQuestlineNode_ContentBase>(Cursor);
		if (!CursorContent) break;
		LabelsTopDown.Insert(SanitizeTagSegment(CursorContent->NodeLabel.ToString()), 0);

		const UEdGraph* Graph = Cursor->GetGraph();
		if (!Graph) break;
		UObject* Outer = Graph->GetOuter();
		if (const UQuestlineNode_Quest* ContainerQuest = Cast<UQuestlineNode_Quest>(Outer))
		{
			Cursor = ContainerQuest;
			continue;
		}
		break; // Reached the top-level asset graph.
	}

	if (LabelsTopDown.IsEmpty()) return NAME_None;

	const FString* PlacementPrefix = ActivePlacementPrefixes.Find(ContainingAsset);
	const FString AssetPrefix = PlacementPrefix ? *PlacementPrefix : SanitizeTagSegment(ContainingAsset->GetEffectiveID());
	return FQuestTagComposer::MakeIdentityTag(AssetPrefix, LabelsTopDown);
}

FName FQuestlineGraphCompiler::ResolveSourceFilterTag(const FIncomingSignalPinSpec& Spec, const UQuestlineGraph* ChildAsset) const
{
	if (!Spec.SourceNodeGuid.IsValid()) return NAME_None;

	// Determine which asset contains the source. Same-asset (empty ParentAsset) uses ChildAsset; cross-asset sync-loads the
	// referenced asset. Then recursively search all graphs in that asset for a content node with matching QuestGuid.
	UQuestlineGraph* SourceAsset = nullptr;
	if (Spec.ParentAsset.IsNull())
	{
		SourceAsset = const_cast<UQuestlineGraph*>(ChildAsset);
	}
	else
	{
		SourceAsset = Cast<UQuestlineGraph>(Spec.ParentAsset.TryLoad());
	}
	if (!SourceAsset || !SourceAsset->QuestlineEdGraph) return NAME_None;

	TFunction<const UQuestlineNode_ContentBase*(const UEdGraph*)> FindByGuid;
	FindByGuid = [&FindByGuid, &Spec](const UEdGraph* Graph) -> const UQuestlineNode_ContentBase*
	{
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (const UQuestlineNode_ContentBase* ContentNode = Cast<UQuestlineNode_ContentBase>(Node))
			{
				if (ContentNode->QuestGuid == Spec.SourceNodeGuid) return ContentNode;
			}
			if (const UQuestlineNode_Quest* QuestNode = Cast<UQuestlineNode_Quest>(Node))
			{
				if (UEdGraph* InnerGraph = QuestNode->GetInnerGraph())
				{
					if (const UQuestlineNode_ContentBase* Found = FindByGuid(InnerGraph)) return Found;
				}
			}
		}
		return nullptr;
	};

	const UQuestlineNode_ContentBase* SourceNode = FindByGuid(SourceAsset->QuestlineEdGraph);
	if (!SourceNode) return NAME_None;

	return ComputeCompiledTagForContentNode(SourceNode, SourceAsset);
}

void FQuestlineGraphCompiler::ResolvePrerequisiteTags(const UQuestlineGraph& Graph)
{
	const auto BindTag = [&](FName& Name, FGameplayTag& Value, bool bRequired)
	{
		if (Name.IsNone()) return;
		Value = BindCompiledName(Name, bRequired);
		Name = NAME_None;
	};
	const auto BindExpression = [&](FPrerequisiteExpression& Expression)
	{
		for (FPrerequisiteExpressionNode& Leaf : Expression.Nodes)
		{
			BindTag(Leaf.PendingQuestTagName, Leaf.LeafQuestTag, true);
			BindTag(Leaf.PendingFactTagName, Leaf.LeafTag, Leaf.Type != EPrerequisiteExpressionType::Leaf_Path || Leaf.bResettableRead);
		}
	};

	for (const auto& [Tag, Node] : Graph.GetCompiledNodes())
	{
		if (!Node) continue;
		BindExpression(Node->PrerequisiteExpression);
		if (auto* Rule = Cast<UQuestPrereqRuleNode>(Node.Get()))
		{
			BindExpression(Rule->Expression);
		}
	}
}

int32 FQuestlineGraphCompiler::CompilePrerequisiteFromOutputPin(
	UEdGraphPin* OutputPin,
	const FString& TagPrefix,
	TArray<FString>& VisitedAssetPaths,
	TSet<const UEdGraphNode*>& OnPath,
	FPrerequisiteExpression& OutExpression)
{
	if (!OutputPin || OutputPin->bOrphanedPin) return INDEX_NONE;
	UEdGraphNode* Node = OutputPin->GetOwningNode();
	if (!Node) return INDEX_NONE;
	
	// A RECURSION STACK, not a visited set. A prerequisite OUTPUT may legitimately feed more than one parent, so the
	// same node can be reached twice by different paths - a shared sub-expression, which must compile into a subtree
	// at EACH occurrence because the expression is a tree of appended nodes. A permanent visited set would return INDEX_NONE
	// the second time and SILENTLY DROP a branch, trading a loud crash for a quiet wrong answer. Marking on entry and
	// clearing on exit separates "seen before" from "seen on the way here", and only the second is a cycle. The schema
	// refuses most cycles at authoring time but not all of them, and this walk must not depend on that: a graph can also
	// arrive from the resolver, from a hand-edited asset, or from an authoring path added later.
	if (OnPath.Contains(Node))
	{
		AddError(FString::Printf(TEXT("[%s] Circular prerequisite wiring at '%s' - a prerequisite chain cannot feed back into itself."),
								 *TagPrefix, *Node->GetNodeTitle(ENodeTitleType::FullTitle).ToString()), Node);
		return INDEX_NONE;
	}
	OnPath.Add(Node);
	ON_SCOPE_EXIT { OnPath.Remove(Node); };

    if (UQuestlineNode_Knot* Knot = Cast<UQuestlineNode_Knot>(Node))
    {
        UEdGraphPin* KnotIn = Knot->FindPin(TEXT("KnotIn"), EGPD_Input);
        if (KnotIn && KnotIn->LinkedTo.Num() > 0)
        {
            return CompilePrerequisiteFromOutputPin(KnotIn->LinkedTo[0], TagPrefix, VisitedAssetPaths, OnPath, OutExpression);
        }
        return INDEX_NONE;
    }
    
    // AND
    if (Cast<UQuestlineNode_PrerequisiteAnd>(Node))
    {
        return CompileCombinatorNode(EPrerequisiteExpressionType::And, Node, TagPrefix, VisitedAssetPaths, OnPath, OutExpression);
    }

    // OR
    if (Cast<UQuestlineNode_PrerequisiteOr>(Node))
    {
        return CompileCombinatorNode(EPrerequisiteExpressionType::Or, Node, TagPrefix, VisitedAssetPaths, OnPath, OutExpression);
    }
    
	// NOT
	if (UQuestlineNode_PrerequisiteNot* NotNode = Cast<UQuestlineNode_PrerequisiteNot>(Node))
	{
		const int32 NodeIndex = OutExpression.AddNot();

		if (UEdGraphPin* CondPin = NotNode->GetPinByRole(EQuestPinRole::PrereqIn))
		{
			if (CondPin->LinkedTo.Num() > 0)
			{
				const int32 ChildIndex = CompilePrerequisiteFromOutputPin(CondPin->LinkedTo[0], TagPrefix, VisitedAssetPaths, OnPath, OutExpression);
				OutExpression.AddCombinatorChild(NodeIndex, ChildIndex);
			}
		}
		return NodeIndex;
	}
	
	// Fact Tag leaf: standalone prereq authoring against an arbitrary World State fact tag. Decoupled from
	// graph topology - designer picks any registered gameplay tag and the leaf gates on its presence.
	if (UQuestlineNode_PrerequisiteFactTag* FactTagNode = Cast<UQuestlineNode_PrerequisiteFactTag>(Node))
	{
		if (!FactTagNode->FactTag.IsValid())
		{
			AddWarning(FString::Printf(TEXT("[%s] A Fact Tag prereq node has no FactTag set and will be skipped."), *TagPrefix), FactTagNode);
			return INDEX_NONE;
		}
		return OutExpression.AddFactLeaf(FactTagNode->FactTag);
	}
	
	// Outcome leaf: context-free prereq authoring against an outcome tag. Decoupled from graph topology AND from
	// any specific quest - satisfies when any quest in the session has resolved with the picked outcome (or any
	// descendant). Backed by Phase 6a outcome-channel publishing + HasAnyQuestResolvedWith hierarchy walk.
	if (UQuestlineNode_PrerequisiteOutcome* OutcomeNode = Cast<UQuestlineNode_PrerequisiteOutcome>(Node))
	{
		if (!OutcomeNode->OutcomeTag.IsValid())
		{
			AddWarning(FString::Printf(TEXT("[%s] An Outcome prereq node has no OutcomeTag set and will be skipped."), *TagPrefix), OutcomeNode);
			return INDEX_NONE;
		}
		return OutExpression.AddOutcomeLeaf(OutcomeNode->OutcomeTag);
	}

	// Getter: resolves to a Leaf on the group's Satisfied tag
	if (UQuestlineNode_PrerequisiteRuleExit* Getter = Cast<UQuestlineNode_PrerequisiteRuleExit>(Node))
	{
		if (!Getter->GroupTag.IsValid())
		{
			AddWarning(FString::Printf(TEXT("[%s] A Prereq Group Getter has no GroupTag set and will be skipped."), *TagPrefix), Getter);
			return INDEX_NONE;
		}
		return OutExpression.AddFactLeaf(Getter->GroupTag);
	}

	// Rule Entry Forward: direct-eval. Inline the Enter pin's linked expression subtree so a local Forward
	// consumer avoids the WorldState roundtrip that a cross-graph Exit would use. Behaviorally equivalent
	// to reading the rule's published tag, but evaluated directly without waiting on the Monitor's publish.
	if (UQuestlineNode_PrerequisiteRuleEntry* Entry = Cast<UQuestlineNode_PrerequisiteRuleEntry>(Node))
	{
		if (!Entry->GroupTag.IsValid())
		{
			AddWarning(FString::Printf(TEXT("[%s] A Prerequisite Rule Entry has no rule tag set and will be skipped."), *TagPrefix), Entry);
			return INDEX_NONE;
		}

		if (UEdGraphPin* EnterPin = Entry->GetPinByRole(EQuestPinRole::PrereqIn))
		{
			if (EnterPin->LinkedTo.Num() > 0)
			{
				return CompilePrerequisiteFromOutputPin(EnterPin->LinkedTo[0], TagPrefix, VisitedAssetPaths, OnPath, OutExpression);
			}
		}

		// No wired expression on Enter: fall back to the tag-read leaf. Same expression a cross-graph Exit
		// compiles to; evaluates false at runtime unless the Monitor has somehow published the tag anyway.
		return OutExpression.AddFactLeaf(Entry->GroupTag);
	}
    
    // Entry node: outcome pin to leaf checking entry outcome fact; "Any Outcome" → parent quest Live fact
    if (const auto* Entry = Cast<UQuestlineNode_Entry>(Node))
    {
    	const FName QuestTagName = FName(*(FQuestTagComposer::IdentityNamespace + TagPrefix));

		if (const FIncomingSignalPinSpec* Signal = Entry->FindExposedSignal(*OutputPin))
		{
			const FName Source = ResolveSourceFilterTag(*Signal, Entry->GetTypedOuter<UQuestlineGraph>());
			if (Source.IsNone())
			{
				AddError(FString::Printf(TEXT("[%s] Cannot resolve the source of Entry prerequisite '%s'."),
					*TagPrefix, *OutputPin->PinName.ToString()), Entry);
				return INDEX_NONE;
			}
			const int32 LeafIndex = OutExpression.AddEntryLeafFromSource(QuestTagName, Signal->Outcome, Source);
			OutExpression.Nodes[LeafIndex].PendingQuestTagName = QuestTagName;
			return LeafIndex;
		}

    	if (UQuestlineNodeBase::GetPinRoleOf(OutputPin) == EQuestPinRole::AnyOutcomeOut)
    	{
    		// The parent quest's Live fact is always set when the inner graph is running
			const int32 LeafIndex = OutExpression.AddFactLeaf(FGameplayTag());
			OutExpression.Nodes[LeafIndex].PendingFactTagName = FQuestTagComposer::MakeStateFact(QuestTagName, EQuestStateLeaf::Live);
			return LeafIndex;
    	}

        const FGameplayTag OutcomeTag = UGameplayTagsManager::Get().RequestGameplayTag(OutputPin->PinName, false);
        if (!OutcomeTag.IsValid())
        {
            AddError(FString::Printf(TEXT("[%s] Entry outcome pin '%s' does not resolve to a valid prerequisite."),
                                       *TagPrefix, *OutputPin->PinName.ToString()), Node);
            return INDEX_NONE;
        }

        // Warn if used in a top-level graph - entry outcome facts are only written when a Quest node receives an IncomingOutcomeTag
        UObject* GraphOuter = Node->GetGraph() ? Node->GetGraph()->GetOuter() : nullptr;
        if (!Cast<UQuestlineNode_Quest>(GraphOuter))
        {
            AddWarning(FString::Printf(TEXT("[%s] Entry outcome '%s' used as prerequisite in a top-level graph - this fact is only set when a parent Quest node is activated with a matching outcome."),
                                       *TagPrefix, *OutcomeTag.ToString()), Node);
        }

    	// Entry pin prereq: stamps a Leaf_Entry leaf carrying (ContextualTag, OutcomeTag). Runtime evaluation reads the
    	// QuestStateSubsystem entry registry via HasEnteredWith; subscription routes through FQuestEntryRecorded-
    	// Event on the parent quest's tag channel.
		const int32 LeafIndex = OutExpression.AddEntryLeaf(QuestTagName, OutcomeTag);
		OutExpression.Nodes[LeafIndex].PendingQuestTagName = QuestTagName;
		return LeafIndex;
    }

    
    // Content node: Success/Failure becomes single Leaf; Any Outcome builds OR(Succeeded, Failed)
    if (Cast<UQuestlineNode_ContentBase>(Node))
    {
		if (UQuestlineNodeBase::GetPinRoleOf(OutputPin) == EQuestPinRole::AnyOutcomeOut)
        {
            const UQuestlineNode_ContentBase* CN = Cast<UQuestlineNode_ContentBase>(Node);
            const FString Label = SanitizeTagSegment(CN->GetNodeTitle(ENodeTitleType::FullTitle).ToString());
            const FName NodeTagName = MakeNodeTagName(TagPrefix, Label);

            // The outcome wildcard covers active output pins, including on a reconstructed node.
            TArray<UEdGraphPin*> OutcomePins;
            for (UEdGraphPin* Pin : Node->Pins)
            {
                if (Pin && !Pin->bOrphanedPin && Pin->Direction == EGPD_Output && Pin->PinType.PinCategory == TEXT("QuestOutcome"))
                    OutcomePins.Add(Pin);
            }

			// No named outcomes. This node is satisfied by Leaf_Completed alone
			if (OutcomePins.IsEmpty())
			{
				const int32 LeafIndex = OutExpression.AddFactLeaf(FGameplayTag());
				OutExpression.Nodes[LeafIndex].PendingFactTagName = FQuestTagComposer::MakeStateFact(NodeTagName, EQuestStateLeaf::Completed);
				return LeafIndex;
			}

			// Build OR over all named output paths. AnyOutcomeOut is satisfied when ANY of the source node's
			// declared paths fires - each path becomes its own Leaf_Path child.
			const int32 OrIndex = OutExpression.AddCombinator(EPrerequisiteExpressionType::Or);
			
			// Resettable-replay scope is per node, so every path leaf for this node shares the same read-mode.
			const bool bResettable = IsNodeTagResettable(NodeTagName);

			for (UEdGraphPin* OutcomePin : OutcomePins)
			{
				if (OutcomePin->PinName.IsNone()) continue;

				// PinName is the path identity directly. Static K2 placements have PinName equal to the
				// outcome tag's name; dynamic placements supply a designer-authored sanitized PathName.
				// Either shape feeds the leaf as-is - no gameplay-tag parsing required, no silent drop
				// when PinName isn't a registered tag.
				//
				// AddPathLeaf may reallocate Nodes; AddCombinatorChild's parent index is reused after the leaf
				// add so the index stays valid (TArray Add returns by value, no dangling reference into the array).
				const int32 LeafIdx = OutExpression.AddPathLeaf(NodeTagName, OutcomePin->PinName, bResettable);
				auto& Leaf = OutExpression.Nodes[LeafIdx];
				Leaf.PendingQuestTagName = NodeTagName;
				Leaf.PendingFactTagName = FQuestTagComposer::MakeNodePathFact(NodeTagName, OutcomePin->PinName);
				OutExpression.AddCombinatorChild(OrIndex, LeafIdx);
			}

			return OrIndex;
        }

    	// Specific path pin (a single named path wired into a prereq input). PinName is the path identity
    	// directly - equal to the outcome tag's name for static K2 placements, or the designer-authored
    	// sanitized PathName for dynamic placements. Either shape feeds Leaf_Path as-is; no gameplay-tag
    	// parsing, no silent drop when PinName isn't a registered tag string. The leaf is satisfied only
    	// when the named quest resolves through THIS specific authored path.
    	const UQuestlineNode_ContentBase* ContentNode = Cast<const UQuestlineNode_ContentBase>(OutputPin->GetOwningNode());
    	if (!ContentNode) return INDEX_NONE;
    	const FString Label = SanitizeTagSegment(ContentNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString());
    	if (Label.IsEmpty()) return INDEX_NONE;
    	const FName NodeTagName = MakeNodeTagName(TagPrefix, Label);
    	if (OutputPin->PinName.IsNone()) return INDEX_NONE;

		const int32 LeafIndex = OutExpression.AddPathLeaf(NodeTagName, OutputPin->PinName, IsNodeTagResettable(NodeTagName));
		auto& Leaf = OutExpression.Nodes[LeafIndex];
		Leaf.PendingQuestTagName = NodeTagName;
		Leaf.PendingFactTagName = FQuestTagComposer::MakeNodePathFact(NodeTagName, OutputPin->PinName);
		return LeafIndex;
    }

    return INDEX_NONE;
}

int32 FQuestlineGraphCompiler::CompileCombinatorNode(
	EPrerequisiteExpressionType Type,
	UEdGraphNode* Node,
	const FString& TagPrefix,
	TArray<FString>& VisitedAssetPaths,
	TSet <const UEdGraphNode*>& OnPath,
	FPrerequisiteExpression& OutExpression)
{
	const int32 NodeIndex = OutExpression.AddCombinator(Type);

    for (UEdGraphPin* Pin : Node->Pins)
    {
        if (Pin->Direction != EGPD_Input) continue;
        for (UEdGraphPin* LinkedPin : Pin->LinkedTo)
        {
            const int32 ChildIndex = CompilePrerequisiteFromOutputPin(LinkedPin, TagPrefix, VisitedAssetPaths, OnPath, OutExpression);
            if (ChildIndex != INDEX_NONE)
            {
                OutExpression.Nodes[NodeIndex].ChildIndices.Add(ChildIndex);
            }
        }
    }
    return NodeIndex;
}

void FQuestlineGraphCompiler::ComputeInnerBoundaryMaps(
	UQuestlineNode_ContentBase* ContentNode,
	const FString& TagPrefix,
	const FString& Label,
	const TMap<FName, TArray<FQuestBoundaryCompletion>>& BoundaryCompletionsByPath,
	TArray<FString>& VisitedAssetPaths,
	TMap<FName, TArray<FQuestBoundaryCompletion>>& OutBoundaryCompletionsByPath)
{
	const FName WrapperTagName = MakeNodeTagName(TagPrefix, Label);

	for (UEdGraphPin* OutputPin : ContentNode->Pins)
	{
		if (OutputPin->Direction != EGPD_Output) continue;
		TArray<FName> UnusedPinTags;
		TArray<FQuestBoundaryCompletion> PinBoundaryCompletions;
		ResolvePinToTags(OutputPin, TagPrefix, BoundaryCompletionsByPath, VisitedAssetPaths, UnusedPinTags, PinBoundaryCompletions);

		auto AccumulateForKey = [&](FName Key, FGameplayTag OutcomeTag)
		{
			// Inherited boundary completions from outer-context cascading - append in order so the
			// outer wrappers complete after this one (cascade semantic: innermost-first).
			for (const FQuestBoundaryCompletion& BC : PinBoundaryCompletions)
			{
				OutBoundaryCompletionsByPath.FindOrAdd(Key).AddUnique(BC);
			}

    		// Register the wrapper's Path fact tag so SetQuestResolved at runtime can resolve and write it.
    		// Without this, RequestGameplayTag returns invalid for the path fact and AddFact is a silent
    		// no-op - Completed appears (its tag is auto-registered by the state-fact infrastructure) but
    		// Path.<Outcome> stays missing. Mirrors the Step branch's path-fact registration in
    		// CompileNodeRegistration (lines ~519-521).
    		if (OutcomeTag.IsValid())
    		{
    			AllCompiledQuestTags.AddUnique(FQuestTagComposer::MakeNodePathFact(WrapperTagName, OutcomeTag.GetTagName()));
    		}

    		// This container's own wrapper completion. Insert at front so it fires before any inherited
    		// outer-cascade completions when the inner graph's Exit walk picks this map up - gives nested
    		// containers the correct innermost-first cascade order.
    		FQuestBoundaryCompletion OwnCompletion;
    		OwnCompletion.WrapperTagName = WrapperTagName;
    		OwnCompletion.OutcomeTag = OutcomeTag;
    		TArray<FQuestBoundaryCompletion>& Bucket = OutBoundaryCompletionsByPath.FindOrAdd(Key);
    		if (!Bucket.Contains(OwnCompletion))
    		{
    			Bucket.Insert(OwnCompletion, 0);
    		}
    	};

        if (OutputPin->PinType.PinCategory == TEXT("QuestOutcome"))
        {
            const FGameplayTag OutcomeTag = UGameplayTagsManager::Get().RequestGameplayTag(OutputPin->PinName, false);
            AccumulateForKey(OutputPin->PinName, OutcomeTag);
        }
        else if (UQuestlineNodeBase::GetPinRoleOf(OutputPin) == EQuestPinRole::AnyOutcomeOut)
        {
            AccumulateForKey(NAME_None, FGameplayTag());
        }
    }
}

FGuid FQuestlineGraphCompiler::CombineGuids(const FGuid& Outer, const FGuid& Inner)
{
	if (!Outer.IsValid()) return Inner;
	return FGuid(
		HashCombine(Outer.A, Inner.A),
		HashCombine(Outer.B, Inner.B),
		HashCombine(Outer.C, Inner.C),
		HashCombine(Outer.D, Inner.D));
}

FPrerequisiteExpression FQuestlineGraphCompiler::CompilePrerequisiteExpression(UEdGraphPin* PrerequisiteInputPin, const FString& TagPrefix, TArray<FString>& VisitedAssetPaths)
{
    FPrerequisiteExpression Expression;
    if (!PrerequisiteInputPin || PrerequisiteInputPin->bOrphanedPin || PrerequisiteInputPin->LinkedTo.IsEmpty()) return Expression;

	// Fresh per root, never shared between expressions - the guard is about one walk's own path, not about what some
	// earlier prerequisite happened to touch.
	TSet<const UEdGraphNode*> OnPath;
    // Extension schemas can accept several sources. The stock compiler
    // cannot infer how to combine them and must not silently drop a wire.
    if (PrerequisiteInputPin->LinkedTo.Num() != 1)
    {
        AddError(TEXT("Multiple prerequisite sources require a matching CompilePrerequisiteExpression override."),
            PrerequisiteInputPin->GetOwningNode());
        return Expression;
    }
    const int32 RootIndex = CompilePrerequisiteFromOutputPin(PrerequisiteInputPin->LinkedTo[0], TagPrefix, VisitedAssetPaths, OnPath, Expression);

    if (RootIndex == INDEX_NONE)
    {
        Expression.Nodes.Reset(); // unresolvable - fall back to Always
    }
    else
    {
        Expression.RootIndex = RootIndex;
    }

    return Expression;
}

void FQuestlineGraphCompiler::ResolveDeactivatedPinToTags(
	UEdGraphPin* FromPin,
	const FString& TagPrefix,
	TArray<FString>& VisitedAssetPaths,
	TArray<FName>& OutActivateTags,
	TArray<FName>& OutDeactivateTags)
{
    for (UEdGraphPin* LinkedPin : FromPin->LinkedTo)
    {
        if (!LinkedPin || LinkedPin->bOrphanedPin) continue;
        UEdGraphNode* Node = LinkedPin->GetOwningNode();

        // Knot: pass through; the output side carries the category context to each destination
        if (UQuestlineNode_Knot* Knot = Cast<UQuestlineNode_Knot>(Node))
        {
            if (UEdGraphPin* KnotOut = Knot->FindPin(TEXT("KnotOut"), EGPD_Output); KnotOut && !KnotOut->bOrphanedPin)
            {
                ResolveDeactivatedPinToTags(KnotOut, TagPrefix, VisitedAssetPaths, OutActivateTags, OutDeactivateTags);
            }
            continue;
        }

        // Content node: classify by which input pin was connected
        if (UQuestlineNode_ContentBase* ContentNode = Cast<UQuestlineNode_ContentBase>(Node))
        {
            const FString Label = SanitizeTagSegment(ContentNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString());
            if (Label.IsEmpty()) continue;
            const FName TagName = MakeNodeTagName(TagPrefix, Label);
            if (TagName.IsNone()) continue;

            if (LinkedPin->PinType.PinCategory == TEXT("QuestActivation"))
            {
                // Deactivated to Activate: activate this node when the source deactivates
                OutActivateTags.AddUnique(TagName);
            }
            else if (LinkedPin->PinType.PinCategory == TEXT("QuestDeactivate"))
            {
                // Deactivated to Deactivate: cascade deactivation to this node
                OutDeactivateTags.AddUnique(TagName);
            }
            continue;
        }

        // Utility node: can only receive Activate, so always goes to OutActivateTags
        if (const FName UtilKey = FindCompiledUtilityKey(*Node, TagPrefix);
            LinkedPin->PinType.PinCategory == TEXT("QuestActivation") && !UtilKey.IsNone())
        {
            OutActivateTags.AddUnique(UtilKey);
        }
    }
}

void FQuestlineGraphCompiler::MergeEntryDeactivatedRouting(
	const UEdGraph* InnerGraph,
	const FString& InnerPrefix,
	TArray<FString>& VisitedAssetPaths,
	TArray<FName>& OutActivateTags,
	TArray<FName>& OutDeactivateTags)
{
	if (!InnerGraph) return;

	for (UEdGraphNode* InnerNode : InnerGraph->Nodes)
	{
		UQuestlineNode_Entry* EntryNode = Cast<UQuestlineNode_Entry>(InnerNode);
		if (!EntryNode) continue;

		UEdGraphPin* DeactivatedPin = EntryNode->GetPinByRole(EQuestPinRole::DeactivatedOut);
		if (!DeactivatedPin || DeactivatedPin->bOrphanedPin || DeactivatedPin->LinkedTo.Num() == 0) continue;

		ResolveDeactivatedPinToTags(DeactivatedPin, InnerPrefix, VisitedAssetPaths, OutActivateTags, OutDeactivateTags);
	}
}

void FQuestlineGraphCompiler::AddNodeNavigationToken(TSharedRef<FTokenizedMessage>& Msg, const UEdGraphNode* Node)
{
    TWeakObjectPtr<UEdGraphNode> WeakNode = const_cast<UEdGraphNode*>(Node);

    Msg->AddToken(FActionToken::Create(
        FText::FromString(Node->GetNodeTitle(ENodeTitleType::ListView).ToString()),
        NSLOCTEXT("SimpleQuestEditor", "GoToNode", "Navigate to this node in the graph editor"),
        FOnActionTokenExecuted::CreateLambda([WeakNode]()
        {
            UEdGraphNode* PinnedNode = WeakNode.Get();
            if (!PinnedNode || !PinnedNode->GetGraph()) return;

            // Walk outer chain to find the UQuestlineGraph asset
            UQuestlineGraph* QuestlineGraph = nullptr;
            for (UObject* Outer = PinnedNode->GetGraph(); Outer; Outer = Outer->GetOuter())
            {
                QuestlineGraph = Cast<UQuestlineGraph>(Outer);
                if (QuestlineGraph) break;
            }
            if (!QuestlineGraph || !GEditor) return;

            // Open the asset editor and navigate to the node
            UAssetEditorSubsystem* EditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
            EditorSubsystem->OpenEditorForAsset(QuestlineGraph);

            if (IAssetEditorInstance* EditorInstance = EditorSubsystem->FindEditorForAsset(QuestlineGraph, false))
            {
                static_cast<FQuestlineGraphEditor*>(EditorInstance)->NavigateToLocation(PinnedNode->GetGraph(), PinnedNode);
            }
        })
    ));
}

void FQuestlineGraphCompiler::AddAssetNavigationToken(TSharedRef<FTokenizedMessage>& Msg, const UObject* Asset)
{
	TWeakObjectPtr<UObject> WeakAsset = const_cast<UObject*>(Asset);

	Msg->AddToken(FActionToken::Create(
		FText::FromString(Asset->GetName()),
		NSLOCTEXT("SimpleQuestEditor", "GoToAsset", "Open this asset"),
		FOnActionTokenExecuted::CreateLambda([WeakAsset]()
		{
			UObject* PinnedAsset = WeakAsset.Get();
			if (!PinnedAsset || !GEditor) return;

			// No location to navigate to, unlike the node token - questline-level rewards are authored in the asset's
			// own details, so opening it is as specific as this can get.
			GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->OpenEditorForAsset(PinnedAsset);
		})
	));
}

bool FQuestlineGraphCompiler::ParallelPathKeysCollide(const FSourcePathKey& A, const FSourcePathKey& B)
{
	if (A.SourceTag != B.SourceTag) return false;
	// AnyPath (NAME_None) on either side absorbs the specific path on the other.
	if (A.Path.IsNone() || B.Path.IsNone()) return true;
	return A.Path == B.Path;
}

void FQuestlineGraphCompiler::EmitParallelPathWarnings()
{
	UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("Surface D: %d setter group(s), %d getter group(s), %d direct-reach destination(s)"),
		GroupSetterSourcesByTag.Num(), GroupGetterDestsByTag.Num(), DirectReachesByDest.Num());

	// Cross-reference pass. For each group tag that has both setters and getters: for every destination the getters reach,
	// check if any direct-reach source at that destination collides with any setter source for the group (under AnyOutcome
	// absorption). Each collision emits one tokenized warning pointing at source, destination, setter, and getter.
	for (const auto& [GroupTag, GetterDests] : GroupGetterDestsByTag)
	{
		const TSet<FSourcePathKey>* SetterSources = GroupSetterSourcesByTag.Find(GroupTag);
		if (!SetterSources || SetterSources->IsEmpty()) continue;

		for (const FName& DestTag : GetterDests)
		{
			const TSet<FSourcePathKey>* DirectSources = DirectReachesByDest.Find(DestTag);
			if (!DirectSources || DirectSources->IsEmpty()) continue;

			for (const FSourcePathKey& SetterSource : *SetterSources)
			{
				for (const FSourcePathKey& DirectSource : *DirectSources)
				{
					if (!ParallelPathKeysCollide(SetterSource, DirectSource)) continue;
					EmitParallelPathCollisionWarning(GroupTag, SetterSource, DirectSource, DestTag);
				}
			}
		}
	}
}

void FQuestlineGraphCompiler::EmitDuplicateOutcomeRoutingWarning(const UEdGraphNode* SourceNode, const UEdGraphPin* SourcePin,
	const FName& DuplicatedPathIdentity, const TArray<TWeakObjectPtr<const UEdGraphNode>>& DuplicateExits, const FString& TagPrefix)
{
	TSharedRef<FTokenizedMessage> Msg = FTokenizedMessage::Create(EMessageSeverity::Warning);

	const FString PinDisplay = SourcePin ? SourcePin->PinName.ToString() : TEXT("<unknown pin>");
	Msg->AddToken(FTextToken::Create(FText::FromString(FString::Printf(
		TEXT("[%s] Output pin '%s' on"), *TagPrefix, *PinDisplay))));

	if (SourceNode) AddNodeNavigationToken(Msg, SourceNode);
	else Msg->AddToken(FTextToken::Create(FText::FromString(TEXT("<unknown source>"))));

	Msg->AddToken(FTextToken::Create(FText::FromString(FString::Printf(
		TEXT("reaches %d Outcome terminals sharing path identity '%s':"), DuplicateExits.Num(), *DuplicatedPathIdentity.ToString()))));

	for (const TWeakObjectPtr<const UEdGraphNode>& WeakExit : DuplicateExits)
	{
		if (const UEdGraphNode* ExitNode = WeakExit.Get())
		{
			AddNodeNavigationToken(Msg, ExitNode);
		}
	}

	Msg->AddToken(FTextToken::Create(FText::FromString(
		TEXT("(Ambiguous authoring: route each distinct path through a single terminal, or change the terminals' tags to be distinct.)"))));

	Messages.Add(Msg);
	NumWarnings++;

	UE_LOG(LogSimpleQuestCompiler, Warning, TEXT("Duplicate path routing: pin '%s' on '%s' reaches %d terminals on path '%s'"),
		*PinDisplay,
		SourceNode ? *SourceNode->GetNodeTitle(ENodeTitleType::ListView).ToString() : TEXT("<unknown>"),
		DuplicateExits.Num(),
		*DuplicatedPathIdentity.ToString());
}

void FQuestlineGraphCompiler::EmitParallelPathCollisionWarning(const FGameplayTag& GroupTag, const FSourcePathKey& SetterSource, const FSourcePathKey& DirectSource, const FName& DestTag)
{
	// Resolve editor-node refs for the navigation tokens. Source and destination come from the compile-tree-wide editor-node
	// map keyed by compiled tag. Setter and getter come from the per-group editor-node maps populated during collection. If
	// any ref is missing, the corresponding slot falls back to a plain-text token showing the tag/name so the message is
	// still readable and informative.
	UEdGraphNode* SourceEdNode = AllCompiledEditorNodes.FindRef(SetterSource.SourceTag);
	UEdGraphNode* DestEdNode = AllCompiledEditorNodes.FindRef(DestTag);

	// Specific setter that contributed SetterSource to this group (not just any setter with the tag).
	UEdGraphNode* SetterEdNode = nullptr;
	if (const TMap<FSourcePathKey, UEdGraphNode*>* Inner = SetterEdNodeByGroupAndSource.Find(GroupTag))
	{
		SetterEdNode = Inner->FindRef(SetterSource);
	}

	// Specific getter that reaches this destination via this group (not just any getter with the tag).
	UEdGraphNode* GetterEdNode = nullptr;
	if (const TMap<FName, UEdGraphNode*>* Inner = GetterEdNodeByGroupAndDest.Find(GroupTag))
	{
		GetterEdNode = Inner->FindRef(DestTag);
	}

	// Prefer the specific path when either side has it; fall back to "any path" for the AnyPath-absorption case.
	const FString PathStr = !DirectSource.Path.IsNone()
		? DirectSource.Path.ToString()
		: (!SetterSource.Path.IsNone() ? SetterSource.Path.ToString() : TEXT("any path"));

	auto NodeTokenOrText = [this](UEdGraphNode* Node, const FString& Fallback, TSharedRef<FTokenizedMessage>& InMsg)
	{
		if (Node) AddNodeNavigationToken(InMsg, Node);
		else InMsg->AddToken(FTextToken::Create(FText::FromString(Fallback)));
	};

	TSharedRef<FTokenizedMessage> Msg = FTokenizedMessage::Create(EMessageSeverity::Warning);
	Msg->AddToken(FTextToken::Create(FText::FromString(FString::Printf(TEXT("Parallel path: path '%s' on"), *PathStr))));
	NodeTokenOrText(SourceEdNode, SetterSource.SourceTag.ToString(), Msg);
	Msg->AddToken(FTextToken::Create(FText::FromString(TEXT("reaches"))));
	NodeTokenOrText(DestEdNode, DestTag.ToString(), Msg);
	Msg->AddToken(FTextToken::Create(FText::FromString(FString::Printf(TEXT("both directly and via activation group '%s' (set by"), *GroupTag.ToString()))));
	NodeTokenOrText(SetterEdNode, GroupTag.ToString(), Msg);
	Msg->AddToken(FTextToken::Create(FText::FromString(TEXT(", received by"))));
	NodeTokenOrText(GetterEdNode, GroupTag.ToString(), Msg);
	Msg->AddToken(FTextToken::Create(FText::FromString(TEXT("). Consider removing one path."))));

	Messages.Add(Msg);
	NumWarnings++;

	UE_LOG(LogSimpleQuestCompiler, Warning,
		TEXT("Surface D parallel path: path '%s' on '%s' reaches '%s' both directly and via group '%s'"),
		*PathStr, *SetterSource.SourceTag.ToString(), *DestTag.ToString(), *GroupTag.ToString());
}

void FQuestlineGraphCompiler::CollectActivationGroupMetadata(UEdGraph* Graph, const FString& TagPrefix)
{
	if (!Graph) return;

	for (UEdGraphNode* Node : Graph->Nodes)
	{
		// ActivationGroupSetter: walk backward from the Activate input to find every (source, outcome) pair that feeds this setter.
		// CollectEffectiveSources handles knots, utility Forward, setter-Forward chains, and dereferences getters to their same-graph
		// setters - transitive sources are captured so a parallel path through a chained group is still detected as a collision.
		if (UQuestlineNode_ActivationGroupEntry* Setter = Cast<UQuestlineNode_ActivationGroupEntry>(Node))
		{
			const FGameplayTag GroupTag = Setter->GetGroupTag();
			if (!GroupTag.IsValid()) continue;

			UEdGraphPin* ActivatePin = Setter->GetPinByRole(EQuestPinRole::ExecIn);
			if (!ActivatePin) continue;

			// CollectEffectiveSources expects an output-side pin it can walk through (knots, utility Forward, setter Forward,
			// getter Forward). Our ActivatePin is an input, so iterate its LinkedTo (each element is an output pin on an upstream
			// node) and call the walker per-link. Sources accumulate into SourcePins across iterations via the shared out-set.
			TSet<const UEdGraphPin*> SourcePins;
			TSet<const UEdGraphNode*> VisitedNodes;
			for (const UEdGraphPin* Linked : ActivatePin->LinkedTo)
			{
				(*TraversalPolicy).CollectEffectiveSources(Linked, SourcePins, VisitedNodes);
			}

			for (const UEdGraphPin* SourcePin : SourcePins)
			{
				if (!SourcePin) continue;
				const UQuestlineNode_ContentBase* SourceContent = Cast<UQuestlineNode_ContentBase>(SourcePin->GetOwningNode());
				if (!SourceContent) continue; // Entry/utility sources have no content-node identity - skip

				const FString Label = Cast<const UQuestlineNode_LinkedQuestline>(SourceContent)
					? SanitizeTagSegment(SourceContent->NodeLabel.ToString())
					: SanitizeTagSegment(SourceContent->GetNodeTitle(ENodeTitleType::FullTitle).ToString());
				const FName SourceTag = MakeNodeTagName(TagPrefix, Label);
				if (SourceTag.IsNone()) continue;

				// Outcome extraction: QuestOutcome pins carry a specific tag; QuestActivation "Any Outcome" leaves the outcome
				// invalid to encode "any outcome from this source" - the collision test absorbs specific keys from the same source.
				FGameplayTag OutcomeTag;
				if (SourcePin->PinType.PinCategory == TEXT("QuestOutcome"))
				{
					OutcomeTag = UGameplayTagsManager::Get().RequestGameplayTag(SourcePin->PinName, false);
					if (!OutcomeTag.IsValid()) continue;
				}

				const FSourcePathKey Key{ SourceTag, OutcomeTag.GetTagName() };
				GroupSetterSourcesByTag.FindOrAdd(GroupTag).Add(Key);
				SetterEdNodeByGroupAndSource.FindOrAdd(GroupTag).Add(Key, Setter);
			}
		}

		// ActivationGroupGetter: walk forward from the Forward output to find every destination it reaches. CollectActivationTerminals
		// terminates at content/exit Activate or Deactivate pins, passing transparently through knots, utility Forward, and
		// setter-Forward chains. Destinations are recorded under the group tag so the analysis pass can cross-reference with
		// setter sources for the same tag.
		if (UQuestlineNode_ActivationGroupExit* Getter = Cast<UQuestlineNode_ActivationGroupExit>(Node))
		{
			const FGameplayTag GroupTag = Getter->GetGroupTag();
			if (!GroupTag.IsValid()) continue;

			UEdGraphPin* ForwardPin = Getter->GetPinByRole(EQuestPinRole::ExecForwardOut);
			if (!ForwardPin) continue;

			TSet<const UEdGraphPin*> Terminals;
			TSet<const UEdGraphNode*> VisitedNodes;
			(*TraversalPolicy).CollectActivationTerminals(ForwardPin, Terminals, VisitedNodes);

			for (const UEdGraphPin* Terminal : Terminals)
			{
				if (!Terminal) continue;
				const UQuestlineNode_ContentBase* DestContent = Cast<UQuestlineNode_ContentBase>(Terminal->GetOwningNode());
				if (!DestContent) continue;

				const FString Label = Cast<const UQuestlineNode_LinkedQuestline>(DestContent)
					? SanitizeTagSegment(DestContent->NodeLabel.ToString())
					: SanitizeTagSegment(DestContent->GetNodeTitle(ENodeTitleType::FullTitle).ToString());
				const FName DestTag = MakeNodeTagName(TagPrefix, Label);
				if (DestTag.IsNone()) continue;

				GroupGetterDestsByTag.FindOrAdd(GroupTag).Add(DestTag);
				GetterEdNodeByGroupAndDest.FindOrAdd(GroupTag).Add(DestTag, Getter);			}
		}
	}
}

bool FQuestlineGraphCompiler::AuthoredOrderLess(const FName A, const FName B) const
{
	auto KeysOf = [this](const FName Tag)
	{
		FQuestOrdering::FAuthoredSiblingKeys Keys;
		if (const TObjectPtr<UQuestNodeBase>* Node = AllCompiledNodes.Find(Tag); Node && *Node)
		{
			Keys.OrderBias = (*Node)->NodeInfo.OrderBias;
		}
		// A node with no editor twin - a synthesized utility - keeps the MAX_int32 defaults and lands at the end of
		// its group. There is nowhere on the canvas it can be said to be.
		if (const UEdGraphNode* Editor = AllCompiledEditorNodes.FindRef(Tag))
		{
			Keys.LayoutY = Editor->NodePosY;
			Keys.LayoutX = Editor->NodePosX;
		}
		return Keys;
	};

	return FQuestOrdering::AuthoredSiblingLess(KeysOf(A), KeysOf(B), A, B);
}

void FQuestlineGraphCompiler::AssignAuthoredPositions()
{
	// Order Bias first, then layout, then name - see AuthoredOrderLess. *** THIS IS WHERE BIAS IS APPLIED, ONCE. ***
	// Because the walk visits in this order, the position it stamps below already encodes the designer's bias, and the
	// runtime comparison can read one integer instead of reasoning about bias and precedence separately.
	auto AuthoredLess = [this](const FName& A, const FName& B) { return AuthoredOrderLess(A, B); };

	// Every way one node leads to another by ACTIVATING it. Outcome routes and the any-outcome route are the obvious
	// ones; the two that are easy to miss are a utility node's Forward (how Start Questline, group entries and the
	// fact nodes pass activation along) and a CONTAINER'S ENTRY LIST - a Step inside a Quest is reached through its
	// container, never through a sibling's outcome, so leaving that out made every inner Step look like an entry
	// point of its own.
	//
	// Deactivation routes are deliberately absent. They tear content down rather than lay it out, and a node
	// reachable only that way has no place in the authored progression - it falls to the layout-order sweep.
	auto SuccessorsOf = [](const UQuestNodeBase* Node, TArray<FName>& Out)
	{
		Out.Reset();
		for (const FName& Tag : Node->NextNodesOnAnyOutcome)
		{
			Out.AddUnique(Tag);
		}
		for (const FName& Tag : Node->NextNodesOnForward)
		{
			Out.AddUnique(Tag);
		}
		for (const TPair<FName, FQuestPathNodeList>& Path : Node->NextNodesByPath)
		{
			for (const FName& Tag : Path.Value.NodeTags)
			{
				Out.AddUnique(Tag);
			}
		}
		if (const UQuest* Container = Cast<const UQuest>(Node))
		{
			for (const FName& Tag : Container->EntryStepTags)
			{
				Out.AddUnique(Tag);
			}
			for (const TPair<FName, FQuestEntryRouteList>& Route : Container->EntryStepTagsByPath)
			{
				for (const FQuestEntryDestination& Dest : Route.Value.Destinations)
				{
					if (!Dest.bDeactivate) Out.AddUnique(Dest.DestTag);
				}
			}
		}
	};

	// Anything another node points at is not a starting point. What is left is the graph's real entries PLUS content
	// nobody wires to - spawned scenarios, activation-group targets, anything started out of band. Both deserve a
	// position, and walking from both is how they get one without a special case.
	TSet<FName> HasIncoming;
	TArray<FName> Scratch;
	for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : AllCompiledNodes)
	{
		if (!Pair.Value) continue;
		SuccessorsOf(Pair.Value, Scratch);
		for (const FName& Tag : Scratch)
		{
			HasIncoming.Add(Tag);
		}
	}

	TArray<FName> Roots;
	for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : AllCompiledNodes)
	{
		if (Pair.Value && !HasIncoming.Contains(Pair.Key))
		{
			Roots.Add(Pair.Key);
		}
	}
	Roots.Sort(AuthoredLess);

	for (const FName& Root : Roots)
	{
		UE_LOG(LogSimpleQuestCompiler, VeryVerbose, TEXT("AssignAuthoredPositions: root '%s'"), *Root.ToString());
	}

	int32 NextPosition = 0;
	TSet<FName> Visited;

	TFunction<void(const FName&)> Visit = [&](const FName& TagName)
	{
		// Also the cycle guard: a loop-back wire revisits a node that already has its position, and the first visit
		// is the authored one - that is where the designer put it in the flow.
		if (Visited.Contains(TagName)) return;
		Visited.Add(TagName);

		UQuestNodeBase* Node = AllCompiledNodes.FindRef(TagName);
		if (!Node) return;
		Node->NodeInfo.AuthoredPosition = NextPosition++;

		TArray<FName> Next;
		SuccessorsOf(Node, Next);
		Next.Sort(AuthoredLess);
		for (const FName& Child : Next)
		{
			Visit(Child);
		}

		// Close the range once everything downstream has been numbered. Whatever this node leads to now sits between
		// its position and this value, which is how a later comparison can tell "I activate you" from "we are peers".
		Node->NodeInfo.AuthoredSubtreeEnd = NextPosition - 1;
	};

	for (const FName& Root : Roots)
	{
		Visit(Root);
	}

	// A cycle with no way in leaves its members unreached by the walk above. Sweep them in layout order so every node
	// carries a real position and nothing is left at the default, which would silently read as "first".
	TArray<FName> Unreached;
	for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : AllCompiledNodes)
	{
		if (Pair.Value && !Visited.Contains(Pair.Key))
		{
			Unreached.Add(Pair.Key);
		}
	}
	Unreached.Sort(AuthoredLess);
	for (const FName& Tag : Unreached)
	{
		Visit(Tag);
	}

	UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("AssignAuthoredPositions: %d node(s) positioned from %d root(s)"),
		NextPosition, Roots.Num());
}

void FQuestlineGraphCompiler::SortRoutingByAuthoredOrder()
{
	// The SAME key the position walk used, so a routing list and the positions can never disagree about sibling order.
	// This used to call the runtime comparator, which meant the compile-time order depended on rules the runtime was
	// meanwhile deriving from the numbers this pass helps produce - circular, and the source of an ordering that
	// contradicted itself. A tag belonging to another asset is not in this compile's maps and reports the neutral
	// defaults, which is the honest result: this compile has no business claiming to know a foreign asset's authoring.
	auto SortNames = [this](TArray<FName>& Names)
	{
		if (Names.Num() < 2) return;
		Names.Sort([this](const FName& A, const FName& B) { return AuthoredOrderLess(A, B); });
	};

	for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : AllCompiledNodes)
	{
		UQuestNodeBase* Node = Pair.Value;
		if (!Node) continue;

		SortNames(Node->NextNodesOnAnyOutcome);
		for (TPair<FName, FQuestPathNodeList>& PathPair : Node->NextNodesByPath)
		{
			SortNames(PathPair.Value.NodeTags);
		}
		if (UQuest* Container = Cast<UQuest>(Node))
		{
			SortNames(Container->EntryStepTags);
		}
	}
}

bool FQuestlineGraphCompiler::ResolveResettable(EResettableReplay Flag, bool bIncoming)
{
	return Flag == EResettableReplay::Enabled ? true : (Flag == EResettableReplay::Disabled ? false : bIncoming);
}

bool FQuestlineGraphCompiler::IsNodeTagResettable(FName CanonicalNodeTag) const
{
	const UQuestNodeBase* Owner = AllCompiledNodes.FindRef(CanonicalNodeTag);
	return Owner && Owner->IsResettableReplay();
}

// -------------------------------------------------------------------------------------------------
// ComputeContainerReachability - post-compile pass populating containment + reachability data
// -------------------------------------------------------------------------------------------------

void FQuestlineGraphCompiler::ComputeContainerReachability(UQuestlineGraph* InGraph)
{
    if (!InGraph) return;

    TRACE_CPUPROFILER_EVENT_SCOPE(FQuestlineGraphCompiler_ComputeContainerReachability);

	// Contextual tags and aliases have been bound together with the exits before publication.
    for (const auto& Pair : InGraph->CompiledNodes)
    {
        UQuestStep* Step = Cast<UQuestStep>(Pair.Value);
        if (!Step) continue;
        Step->AncestorContainerTags.Reset();
        FName Cursor = ImmediateContainerByTag.FindRef(Pair.Key);
        while (Cursor != NAME_None)
        {
            const auto* Ancestor = InGraph->CompiledNodes.FindRef(Cursor).Get();
            const FGameplayTag CursorTag = Ancestor ? Ancestor->GetContextualTag() : FGameplayTag{};
            if (CursorTag.IsValid())
            {
                Step->AncestorContainerTags.Add(CursorTag);
            }
            Cursor = ImmediateContainerByTag.FindRef(Cursor);
        }
    }

    // ---- Step 2: Per-container InnerStepTags (any-depth Steps inside) ----
    // Iterate Steps and back-fill each ancestor's InnerStepTags. Result is: a Step's ContextualTag appears in the
    // InnerStepTags of every container in its ancestor chain.
    for (const auto& Pair : InGraph->CompiledNodes)
    {
        UQuestStep* Step = Cast<UQuestStep>(Pair.Value);
        if (!Step || !Step->ContextualTag.IsValid()) continue;
        for (const FGameplayTag& AncestorTag : Step->AncestorContainerTags)
        {
            UQuestNodeBase* AncestorInstance = InGraph->CompiledNodes.FindRef(AncestorTag.GetTagName()).Get();
            if (UQuest* AncestorQuest = Cast<UQuest>(AncestorInstance))
            {
                AncestorQuest->InnerStepTags.AddUnique(Step->ContextualTag);
            }
        }
    }

    // ---- Step 3: Per-container ReachableStepsByActivatePin via routing walk filtered by containment ----
    auto IsInsideContainer = [this](FName CandidateTag, FName ContainerTagName) -> bool
    {
        FName Cursor = ImmediateContainerByTag.FindRef(CandidateTag);
        while (Cursor != NAME_None)
        {
            if (Cursor == ContainerTagName) return true;
            Cursor = ImmediateContainerByTag.FindRef(Cursor);
        }
        return false;
    };

    // Activation-immediate reachability - follow ONLY entry routes (entry pins of nested wrappers; utility
    // node forward outputs). Skip completion outputs (NextNodesByPath / NextNodesOnAnyOutcome on Steps and
    // wrappers): those represent "Step finishes, then next thing activates," not "this pin's give-acceptance
    // immediately activates that Step." Phase 6's giver gate skip should fire only when all Steps that this
    // pin's activation IMMEDIATELY enables are already Live; downstream outcome-chain Steps don't count.
    TFunction<TArray<FGameplayTag>(UQuest*, const TArray<FName>&)> WalkEntryReachable;
    WalkEntryReachable = [&](UQuest* Container, const TArray<FName>& EntryDestinations) -> TArray<FGameplayTag>
    {
        TSet<FName> Visited;
        TArray<FName> Frontier = EntryDestinations;
        TArray<FGameplayTag> Reached;
        const FName ContainerTagName = Container->ContextualTag.GetTagName();

        while (Frontier.Num() > 0)
        {
            const FName Current = Frontier.Pop(EAllowShrinking::No);
            if (Visited.Contains(Current)) continue;
            Visited.Add(Current);

            UQuestNodeBase* Node = InGraph->CompiledNodes.FindRef(Current).Get();
            if (!Node) continue;

            if (UQuestStep* Step = Cast<UQuestStep>(Node))
            {
                if (Step->ContextualTag.IsValid()) Reached.AddUnique(Step->ContextualTag);
                // Don't follow Step's outcomes - those are completion routes.
            }
            else if (UQuest* InnerWrapper = Cast<UQuest>(Node))
            {
                // Recurse into the nested wrapper's any-outcome entry routes. Outer's entry to inner via
                // wrapper.Activate corresponds to inner's any-outcome entry pin (inner.EntryStepTags). Don't
                // absorb inner.InnerStepTags or follow inner's outer outcomes - those include outcome-chain
                // Steps that activate later, not immediately on this pin's give-acceptance.
                const TArray<FGameplayTag> InnerReached = WalkEntryReachable(InnerWrapper, InnerWrapper->GetEntryStepTags());
                for (const FGameplayTag& T : InnerReached) Reached.AddUnique(T);
            }
            else
            {
                // Utility / control node - follow NextNodesOnForward (activation-forward wire, not completion).
                for (FName Dest : Node->GetNextNodesOnForward())
                {
                    if (IsInsideContainer(Dest, ContainerTagName)) Frontier.Add(Dest);
                }
            }
        }
        return Reached;
    };

    for (const auto& Pair : InGraph->CompiledNodes)
    {
        UQuest* Container = Cast<UQuest>(Pair.Value);
        if (!Container) continue;

        Container->ReachableStepsByActivatePin.Reset();
        auto& ByTarget = Container->ReachableStepsByEntryTarget;
        ByTarget.Reset();
        const auto RecordReachability = [&](FName Target)
        {
            if (!ByTarget.Contains(Target))
                ByTarget.Add(Target, {WalkEntryReachable(Container, TArray<FName>{Target})});
        };
        for (FName Entry : Container->GetEntryStepTags()) RecordReachability(Entry);

        // Any-Outcome entry pin: stored under NAME_None.
        FQuestReachableSteps AnySteps;
        AnySteps.StepTags = WalkEntryReachable(Container, Container->GetEntryStepTags());
        Container->ReachableStepsByActivatePin.Add(NAME_None, MoveTemp(AnySteps));

        // Per-path entry pins - keys mirror EntryStepTagsByPath.
        for (const auto& EntryPair : Container->GetEntryStepTagsByPath())
        {
            TArray<FName> PathDests;
            PathDests.Reserve(EntryPair.Value.Destinations.Num());
            for (const FQuestEntryDestination& Dest : EntryPair.Value.Destinations)
            {
                if (Dest.bDeactivate) continue;
                PathDests.Add(Dest.DestTag);
                RecordReachability(Dest.DestTag);
            }
            FQuestReachableSteps PathSteps;
            PathSteps.StepTags = WalkEntryReachable(Container, PathDests);
            Container->ReachableStepsByActivatePin.Add(EntryPair.Key, MoveTemp(PathSteps));
        }
    }

    // ---- Step 4: Verbose log dump for verification ----
    UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("ComputeContainerReachability: graph '%s' - %d compiled node(s)"),
        *InGraph->GetName(), InGraph->CompiledNodes.Num());

    for (const auto& Pair : InGraph->CompiledNodes)
    {
        if (UQuest* Container = Cast<UQuest>(Pair.Value))
        {
            UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("  Container '%s' - %d inner Step(s), %d Activate-pin entry(s)"),
                *Pair.Key.ToString(), Container->InnerStepTags.Num(), Container->ReachableStepsByActivatePin.Num());
            for (const FGameplayTag& T : Container->InnerStepTags)
            {
                UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("    InnerStep: %s"), *T.GetTagName().ToString());
            }
            for (const auto& PinPair : Container->ReachableStepsByActivatePin)
            {
                const FString PinLabel = (PinPair.Key == NAME_None) ? TEXT("AnyOutcome") : PinPair.Key.ToString();
                UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("    ActivatePin '%s' → %d Step(s)"),
                    *PinLabel, PinPair.Value.StepTags.Num());
                for (const FGameplayTag& T : PinPair.Value.StepTags)
                {
                    UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("      reachable Step: %s"), *T.GetTagName().ToString());
                }
            }
        }
        else if (UQuestStep* Step = Cast<UQuestStep>(Pair.Value))
        {
            FString AncestorList;
            for (const FGameplayTag& T : Step->AncestorContainerTags)
            {
                if (!AncestorList.IsEmpty()) AncestorList += TEXT(" → ");
                AncestorList += T.GetTagName().ToString();
            }
            if (AncestorList.IsEmpty()) AncestorList = TEXT("(root)");
            UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("  Step '%s' - Ancestors=[%s]"),
                *Pair.Key.ToString(), *AncestorList);
        }
    }
}

void FQuestlineGraphCompiler::BuildRewardManifest(UQuestlineGraph* InGraph)
{
	if (!InGraph) return;

	// Collect reward-node keys reachable from a seed set of route destinations. Reward nodes are collected AND
	// traversed (chained rewards downstream of a reward still count); other utils pass through; content nodes stop.
	auto WalkRewards = [InGraph](const TArray<FName>& Seed) -> TArray<FName>
	{
		TArray<FName> Result;
		TArray<FName> Frontier = Seed;
		TSet<FName>   Visited;

		while (Frontier.Num() > 0)
		{
			const FName Key = Frontier.Pop(EAllowShrinking::No);
			if (Visited.Contains(Key)) continue;
			Visited.Add(Key);

			UQuestNodeBase* Node = InGraph->CompiledNodes.FindRef(Key).Get();
			if (!Node) continue;

			if (Cast<UQuestRewardNode>(Node))
			{
				Result.AddUnique(Key);
				Frontier.Append(Node->GetNextNodesOnForward().Array());		// chained rewards + trailing utils
			}
			else if (Cast<UQuestStep>(Node) || Cast<UQuest>(Node))
			{
				// Next lifecycle unit - its rewards are its own. Stop here.
			}
			else
			{
				Frontier.Append(Node->GetNextNodesOnForward().Array());		// pass-through util (Add Fact, gate, ...)
			}
		}
		return Result;
	};

	for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : InGraph->CompiledNodes)
	{
		UQuestNodeBase* Node = Pair.Value.Get();
		if (!Node || !(Cast<UQuestStep>(Node) || Cast<UQuest>(Node))) continue;		// only completing nodes advertise

		Node->ReachableRewardsByPath.Reset();

		// Map each Step path to its registered outcome tag (invalid for dynamic paths). Containers always route on
		// registered outcome tags, so their path key IS the tag name - no descriptor lookup needed.
		TMap<FName, FGameplayTag> OutcomeByPath;
		if (const UQuestStep* Step = Cast<UQuestStep>(Node))
		{
			for (const FObjectivePathDescriptor& Desc : FSimpleQuestEditorUtilities::DiscoverObjectivePaths(Step->GetQuestObjective().LoadSynchronous()))
			{
				OutcomeByPath.Add(Desc.Identity, Desc.Outcome);
			}
		}
		const bool bIsStepNode = Cast<UQuestStep>(Node) != nullptr;

		auto LabelForPath = [&](FName PathId) -> FText
		{
			if (PathId.IsNone()) return NSLOCTEXT("SimpleQuest", "RewardPathOnCompletion", "On completion");
			// The outcome tag: for a Step, from the descriptor; for a container, the path key is itself a registered tag.
			const FGameplayTag Outcome = bIsStepNode ? OutcomeByPath.FindRef(PathId)
													 : UGameplayTagsManager::Get().RequestGameplayTag(PathId, false);
			// Culture-invariant, NOT FromString. A keyless FText gets a fresh localization key minted for it every time
			// the package saves, so the next compile regenerates the keyless version, the two compare unequal, and the
			// asset dirties again with no authored change behind it. These labels are gameplay-tag leaf names rather
			// than authored prose - there is nothing to translate - so marking them invariant is both the fix and an
			// accurate description of what they are. The "On completion" literal above keeps its NSLOCTEXT key and is
			// stable precisely because it has one.
			if (!Outcome.IsValid()) return FText::AsCultureInvariant(PathId.ToString());	// dynamic PathName - show as authored
			const FString Full = Outcome.ToString();										// registered tag - show the leaf
			int32 Dot; return FText::AsCultureInvariant(Full.FindLastChar(TEXT('.'), Dot) ? Full.RightChop(Dot + 1) : Full);
		};

		// Any-outcome bucket (NAME_None).
		if (TArray<FName> AnyRewards = WalkRewards(Node->GetNextNodesOnAnyOutcome()); AnyRewards.Num() > 0)
		{
			Node->ReachableRewardsByPath.Add(NAME_None, { LabelForPath(NAME_None), MoveTemp(AnyRewards) });
		}

		// Per-path buckets - keys mirror NextNodesByPath.
		for (const TPair<FName, FQuestPathNodeList>& PathPair : Node->GetNextNodesByPath())
		{
			if (TArray<FName> PathRewards = WalkRewards(PathPair.Value.NodeTags); PathRewards.Num() > 0)
			{
				Node->ReachableRewardsByPath.Add(PathPair.Key, { LabelForPath(PathPair.Key), MoveTemp(PathRewards) });
			}
		}
		
		UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("BuildRewardManifest: '%s' advertises rewards on %d path(s)"),
			*Node->GetName(),
			Node->ReachableRewardsByPath.Num());
	}
}

// Bind one named plan in both modes. Inspection must never register missing names.
// UE's serialized-name path retains the spelling, including in the compiled dump.
FGameplayTag FQuestlineGraphCompiler::BindCompiledName(FName Name, bool bRequired)
{
	FGameplayTag Tag = FGameplayTag::RequestGameplayTag(Name, false);
	if (Tag.IsValid()) return Tag;
	if (!Name.IsNone() && (PlannedNames.Contains(Name) || (VerificationCopy && bRequired)))
	{
		UGameplayTagsManager::Get().ImportSingleGameplayTag(Tag, Name, true);
		if (Tag.GetTagName() == Name)
		{
			if (VerificationCopy) bVerifiedByNameOnly = true;
			return Tag;
		}
	}
	if (!bRequired) return {};
	AddError(FString::Printf(TEXT("Cannot bind required graph identity or prerequisite '%s'."), *Name.ToString()));
	return {};
}

bool FQuestlineGraphCompiler::MaterializeGraphIdentities(UQuestlineGraph& Pending, bool bMaterialize)
{
	// Before committing, only this graph's own names can be new. Missing external dependencies fail.
	PlannedNames.Reset();
	ON_SCOPE_EXIT { PlannedNames.Reset(); };
	if (bMaterialize)
		for (FName Key : Pending.CompiledQuestTags)
			FQuestTagComposer::ForEachCompiledName(Key, [this](FName Name) { PlannedNames.Add(Name); });
	for (const auto& [Name, Node] : Pending.CompiledNodes)
	{
		if (!Node || Name.ToString().StartsWith(TEXT("Util_"))) continue;
		Node->ContextualTag = BindCompiledName(Name, bMaterialize);
		Node->NodeInfo.QuestTag = Node->ContextualTag;
		Node->AssetScopedAliasTags.Reset();
		if (const auto* Aliases = CompiledAliasFNamesByContextualTag.Find(Name))
		{
			for (const FName Alias : *Aliases)
			{
				const auto Tag = BindCompiledName(Alias, bMaterialize);
				if (Tag.IsValid()) Node->AssetScopedAliasTags.Add(Tag);
			}
		}
	}
	if (!bMaterialize) return !bHasErrors;
	// Compiled keys include node, alias and path names that are never bound by the exit pass.
	// A published parent can still contain new placements with unpublished keys.
	if (VerificationCopy)
	{
		bVerifiedByNameOnly |= Pending.CompiledQuestTags.ContainsByPredicate([](FName Key)
		{
			return !FGameplayTag::RequestGameplayTag(Key, false).IsValid();
		});
	}
	BindCompiledName(Pending.CompiledIdentityTag);
	ResolvePrerequisiteTags(Pending);
	for (const auto& [Placement, Identity] : LinkedAssetIdentities)
	{
		Placement->LinkedInnerIdentityTag = BindCompiledName(Identity);
	}
	auto Materialize = [&](const TArray<FNamedGraphResolution>& Names, TArray<FQuestGraphResolution>& Out)
	{
		for (const FNamedGraphResolution& Resolution : Names)
		{
			const FGameplayTag Tag = BindCompiledName(Resolution.Identity);
			if (Tag.IsValid()) Out.Add({Tag, Resolution.Outcome, Resolution.PlacementTagName});
		}
	};
	for (const auto& [NodeTag, Routes] : GraphExitRoutes)
	{
		UQuestNodeBase* Node = Pending.CompiledNodes.FindRef(NodeTag);
		if (!Node) continue;

		Materialize(Routes.AnyOutcome, Node->ResolvedGraphsOnAnyOutcome);
		Materialize(Routes.Forward, Node->ResolvedGraphsOnForward);
		for (const auto& [Path, Exits] : Routes.ByPath)
		{
			Materialize(Exits, Node->NextNodesByPath.FindChecked(Path).ResolvedGraphs);
		}
	}
	return !bHasErrors;
}

void FQuestlineGraphCompiler::RefuseOverlappingExitAttribution(UQuestlineGraph* InGraph)
{
	for (const auto& [NodeTag, Node] : InGraph->CompiledNodes)
	{
		if (!Node) continue;
		const FGraphExitRoutes* Routes = GraphExitRoutes.Find(NodeTag);

		TSet<FName> Paths{ NAME_None };
		for (const auto& [Path, Destinations] : Node->NextNodesByPath) Paths.Add(Path);
		if (Routes)
		{
			for (const auto& [Path, Resolutions] : Routes->ByPath) Paths.Add(Path);
		}

		for (FName Path : Paths)
		{
			TArray<FNamedGraphResolution> Seen;
			TArray<FNamedGraphResolution> Duplicates;
			auto CollectResolutions = [&](const TArray<FNamedGraphResolution>& Resolutions)
			{
				for (const auto& Resolution : Resolutions)
				{
					if (Seen.Contains(Resolution)) Duplicates.AddUnique(Resolution);
					else Seen.Add(Resolution);
				}
			};

			// The manager deduplicates immediate destinations within a completion. Each subsequent Forward is
			// a separate delivery, so re-visiting a utility through another route can resolve the same quest twice.
			TSet<FName> DirectDestinations;
			TMap<FName, int32> ForwardVisits;
			TFunction<void(FName)> FollowForward = [&](FName Destination)
			{
				const UQuestNodeBase* Next = InGraph->CompiledNodes.FindRef(Destination);
				if (!Next || Next->IsA<UPrereqGateNode>() || Next->IsA<UActivationGroupListenerNode>()) return;

				int32& Visits = ForwardVisits.FindOrAdd(Destination);
				if (Visits >= 2) return; // Two deliveries suffice to prove a duplicate and bound cyclic traversal.
				++Visits;
				if (const auto* Forward = GraphExitRoutes.Find(Destination)) CollectResolutions(Forward->Forward);
				for (FName NextDestination : Next->NextNodesOnForward) FollowForward(NextDestination);
			};
			auto FollowDirect = [&](const TArray<FName>& Destinations)
			{
				for (FName Destination : Destinations)
				{
					bool bAlreadyActivated = false;
					DirectDestinations.Add(Destination, &bAlreadyActivated);
					if (!bAlreadyActivated) FollowForward(Destination);
				}
			};

			if (!Path.IsNone())
			{
				if (const auto* Named = Routes ? Routes->ByPath.Find(Path) : nullptr) CollectResolutions(*Named);
				if (const auto* Destinations = Node->NextNodesByPath.Find(Path)) FollowDirect(Destinations->NodeTags);
			}
			if (Routes) CollectResolutions(Routes->AnyOutcome);
			FollowDirect(Node->NextNodesOnAnyOutcome);

			for (const FNamedGraphResolution& Resolution : Duplicates)
			{
				const UEdGraphNode* DiagnosticNode = InGraph->CompiledEditorNodes.FindRef(NodeTag);
				AddError(FString::Printf(TEXT("[%s] reaches a questline end node resolving with '%s' more than once for one completion (%s). "
					"Remove the duplicate route, including any immediate Forward connections."),
					*NodeTag.ToString(), *Resolution.Outcome.ToString(), Path.IsNone() ? TEXT("Any Outcome") : *Path.ToString()), DiagnosticNode);
			}
		}
	}
}

// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Resolver/QuestGraphBuilder.h"
#include "Graph/QuestTopology.h"
#include "Resolver/QuestBundleTransforms.h"

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "Nodes/QuestlineNodeBase.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Resolver/QuestDataBundle.h"
#include "Resolver/QuestEdgeVerbs.h"
#include "Resolver/QuestInstancedChildren.h"
#include "Resolver/QuestRowRestore.h"
#include "SimpleQuestLog.h"
#include "Utilities/SimpleQuestEditorUtils.h"


UEdGraphNode* SpawnQuestNodeFromRow(UEdGraph* TargetGraph, const FQuestDataRow& Row, const FQuestDataBundle& Bundle,
                               TMap<FString, UEdGraphNode*>& NodeByKey, TSet<FString>& Consumed, TArray<FString>& Warnings)
{
	const FString ClassName = Row.Get(TEXT("class"));
	UClass* Class = ResolveQuestBundleClass(ClassName);
	if (!Class) { Warnings.Add(FString::Printf(TEXT("unknown node class '%s' for key '%s'"), *ClassName, *Row.Key)); return nullptr; }

	UEdGraphNode* Node = NewObject<UEdGraphNode>(TargetGraph, Class, NAME_None, RF_Transactional);
	TargetGraph->AddNode(Node, false, false);
	Node->CreateNewGuid();
	Node->PostPlacedNewNode();
	Node->AllocateDefaultPins();

	// The provider can declare a semantic key independently of its spelling. Only an untyped row
	// can use an exported GUID as the editor identity. Preserve other keys as authored and mint
	// a deterministic node GUID so re-imports and cross-asset references are stable.
	// NewDeterministicGuid is a pure name-based hash (no process/build state), so the same id always mints the same
	// GUID. Edge wiring is unaffected: NodeByKey is keyed by the row-key STRING, never this GUID.
	if (UQuestlineNodeBase* QNode = Cast<UQuestlineNodeBase>(Node))
	{
		FGuid ParsedGuid;
		if (!Row.bSemanticKey && FGuid::Parse(Row.Key, ParsedGuid))
		{
			QNode->QuestGuid = ParsedGuid;   // round-trip: preserve our exported GUID verbatim
			// (A GUID key came from our own export; there's no studio-semantic key to preserve - leave ImportSourceKey empty.)
		}
		else
		{
			// Fresh authoring: mint a stable GUID from the semantic key, namespaced so it can't collide with a
			// different consumer's deterministic GUIDs.
			QNode->QuestGuid = FGuid::NewDeterministicGuid(FString(TEXT("SimpleQuest.Import.")) + Row.Key);
			// Preserve the original key STRING so reverse-export can write it back verbatim (the GUID hash isn't invertible).
			QNode->ImportSourceKey = Row.Key;
		}
	}
	RestoreQuestRowProperties(Node, Row, Warnings);

	TSet<FString> LocalConsumed;
	ReattachQuestInstancedChildren(Node, Row.Key, Bundle, LocalConsumed, Warnings);
	Consumed.Append(LocalConsumed);

	NodeByKey.Add(Row.Key, Node);
	return Node;
}

/**
 * Remove schema-seeded default nodes (the auto-Entry) from a freshly-created graph so it's populated purely from
 * exported rows. Safe: CreateInnerGraph / the factory only use the default Entry as a starting affordance - nothing
 * retains it; the graph's Entry is always re-found by class (verified: CreateInnerGraph holds no ref, callers scan
 * Graph->Nodes for the Entry type). Schema + (for inner graphs) the change subscription are unaffected.
 */
void ClearQuestGraphDefaults(UEdGraph* Graph)
{
	if (!Graph) return;
	TArray<UEdGraphNode*> ToRemove = Graph->Nodes;   // copy - RemoveNode mutates the array
	for (UEdGraphNode* N : ToRemove)
	{
		if (N) Graph->RemoveNode(N);
	}
}

void ImportQuestGraphLevel(UEdGraph* TargetGraph, const FString& GraphCell, const FQuestDataBundle& Bundle,
					  const TMap<FString, const FQuestDataRow*>& NodeRowsByKey,
					  TMap<FString, UEdGraphNode*>& NodeByKey, TSet<FString>& Consumed, TArray<FString>& Warnings)
{
	ClearQuestGraphDefaults(TargetGraph);   // populate entirely from rows (incl. the exported Entry) - no double-Entry

	for (const auto& Pair : NodeRowsByKey)
	{
		const FQuestDataRow* Row = Pair.Value;
		if (QuestGraphLevel(*Row) != GraphCell) continue;
		if (NodeByKey.Contains(Row->Key))
		{
			Warnings.Add(FString::Printf(TEXT("Duplicate or recursive node '%s'."), *Row->Key));
			continue;
		}

		UEdGraphNode* Node = SpawnQuestNodeFromRow(TargetGraph, *Row, Bundle, NodeByKey, Consumed, Warnings);
		if (!Node) continue;

		if (UQuestlineNode_Quest* Quest = Cast<UQuestlineNode_Quest>(Node))
		{
			UEdGraph* Inner = Quest->GetInnerGraph();   // exists post-Finalize (PostPlacedNewNode -> CreateInnerGraph)
			if (!Inner) { Warnings.Add(FString::Printf(TEXT("container '%s' has no inner graph"), *Row->Key)); continue; }
			ImportQuestGraphLevel(Inner, Row->Key, Bundle, NodeRowsByKey, NodeByKey, Consumed, Warnings);
		}
	}
}

/**
 * After all nodes exist + properties are restored, regenerate property-derived pins by calling each node type's
 * refresh hook. ORDER MATTERS: a container's outcome pins derive from its inner graph's Exits, so inner graphs must
 * be refreshed before their containers. We achieve innermost-first by processing nodes in descending graph DEPTH
 * (depth = how many container-key hops from root). LinkedQuestline derives from the on-disk linked asset (order-
 * independent). Step/Entry derive from their own restored properties (order-independent).
 */
static int32 GraphDepthOf(const FQuestDataRow* Row, const TMap<FString, const FQuestDataRow*>& NodeRowsByKey)
{
	int32 Depth = 0;
	FString Cell = QuestGraphLevel(*Row);
	while (Cell != TEXT("root") && Depth < NodeRowsByKey.Num())
	{
		++Depth;
		const FQuestDataRow* const* Parent = NodeRowsByKey.Find(Cell);
		if (!Parent) break;
		Cell = QuestGraphLevel(**Parent);
	}
	return Depth;
}

void RefreshQuestNodePins(const FQuestDataBundle& Bundle, const TMap<FString, const FQuestDataRow*>& NodeRowsByKey,
                     const TMap<FString, UEdGraphNode*>& NodeByKey, TArray<FString>& Warnings)
{
	// Order node keys by descending depth (innermost graphs first).
	TArray<FString> Keys;
	NodeByKey.GetKeys(Keys);
	Keys.Sort([&](const FString& A, const FString& B)
	{
		const FQuestDataRow* const* RA = NodeRowsByKey.Find(A);
		const FQuestDataRow* const* RB = NodeRowsByKey.Find(B);
		const int32 DA = RA ? GraphDepthOf(*RA, NodeRowsByKey) : 0;
		const int32 DB = RB ? GraphDepthOf(*RB, NodeRowsByKey) : 0;
		return DA > DB;   // deeper first
	});

	for (const FString& Key : Keys)
	{
		// Each node type rebuilds its own pins from its restored data: outcome pins, AND/OR condition pins, and the optional
		// deactivation pins, which AllocateDefaultPins skipped because it ran BEFORE the property restore. The editor's
		// Refresh Nodes runs the same hook. Deeper-first order still matters: a Quest reads its inner graph's Exits.
		if (UQuestlineNodeBase* QuestNode = Cast<UQuestlineNodeBase>(NodeByKey[Key]))
		{
			QuestNode->RefreshPinsFromData();
		}
	}
}

UEdGraphPin* ResolveQuestSourcePin(UEdGraphNode* Node, const FString& EdgeType, bool* bAmbiguous)
{
	if (bAmbiguous) *bAmbiguous = false;
	const auto Selector = QuestEdgeVerbs::Parse(EdgeType);
	const FString& PinName = Selector.PinName;
	const FName Category = Selector.SourceCategory;
	if (Category.IsNone()) return nullptr;

	bool bMultiple = false;
	auto FindOutput = [&](auto Matches) -> UEdGraphPin*
	{
		UEdGraphPin* Match = nullptr;
		for (UEdGraphPin* Pin : Node->Pins)
		{
			if (!Pin || Pin->Direction != EGPD_Output || Pin->bOrphanedPin || Pin->PinType.PinCategory != Category || !Matches(*Pin)) continue;
			if (PinName.IsEmpty()) return Pin; // Unqualified selectors still mean the primary output of this type.
			if (Match)
			{
				bMultiple = true;
				return nullptr;
			}
			Match = Pin;
		}
		return Match;
	};

	UEdGraphPin* Match = FindOutput([&](const UEdGraphPin& Pin)
	{
		return PinName.IsEmpty() || Pin.PinName.ToString() == PinName;
	});
	if (!Match && !bMultiple && PinName == TEXT("Out") && Category == TEXT("QuestPrerequisite"))
	{
		// Exports preceding the AND combinator rename used feeds-prereq(Out).
		Match = FindOutput([](const UEdGraphPin& Pin) { return Pin.PinName == TEXT("PrereqOut"); });
	}
	if (!Match && !bMultiple && Category == TEXT("QuestOutcome"))
	{
		Match = FindOutput([&](const UEdGraphPin& Pin)
		{
			return FSimpleQuestEditorUtilities::GetOutcomeLabel(Pin.PinName).ToString() == PinName;
		});
	}
	if (bAmbiguous) *bAmbiguous = bMultiple;
	return Match;
}

UEdGraphPin* ResolveQuestInput(const UEdGraphNode& Node, FName SourceCategory, const FString& EdgeType,
	EQuestInputUse Use, const UEdGraphPin* Source, bool* bAmbiguous)
{
	if (bAmbiguous) *bAmbiguous = false;
	const FName Explicit = QuestEdgeVerbs::Parse(EdgeType).ExplicitTarget;
	const FName Category = Explicit.IsNone() ? QuestEdgeVerbs::DefaultTargetCategory(SourceCategory) : Explicit;
	const FName Prerequisite(TEXT("QuestPrerequisite"));
	UEdGraphPin* Match = nullptr;
	for (UEdGraphPin* Pin : Node.Pins)
	{
		if (!Pin || Pin->Direction != EGPD_Input || Pin->bOrphanedPin) continue;
		if (Use == EQuestInputUse::Disconnect && (!Source || !Source->LinkedTo.Contains(Pin))) continue;
		// Numbered conditions are interchangeable in legacy data. Only creation consumes a free slot.
		if (QuestTopology::IsConditionSlot(*Pin))
		{
			if ((Explicit.IsNone() || Explicit == Prerequisite) && (Use != EQuestInputUse::Connect || Pin->LinkedTo.IsEmpty()))
				return Pin;
		}
		else if (Pin->PinType.PinCategory == Category)
		{
			if (Match)
			{
				if (bAmbiguous) *bAmbiguous = true;
				return nullptr;
			}
			Match = Pin;
		}
	}
	return Match;
}

UEdGraphPin* ResolveQuestDestPin(UEdGraphNode* Node, FName SourceCategory, const FString& EdgeType)
{
	return Node ? ResolveQuestInput(*Node, SourceCategory, EdgeType, EQuestInputUse::Connect) : nullptr;
}

bool WireQuestEdges(const FQuestDataBundle& Bundle, const TMap<FString, UEdGraphNode*>& NodeByKey,
               const TSet<FString>& ConsumedChildKeys, TArray<FString>& Warnings, FString& Error)
{
	for (const FQuestDataEdge& E : Bundle.Edges)
	{
		// contains edges are NOT wiring - they're the instanced-reattach record. Cross-check (D1's completeness
		// property, kept as a tripwire): every contains edge's child must have been consumed by the property walk.
		if (E.Type.StartsWith(TEXT("contains")))
		{
			// Two distinct "contains" kinds share the verb: contains(InnerGraph) is a container->inner-NODE edge
			// (those nodes are spawned by ImportQuestGraphLevel, not reattached), while contains(<prop>[i]) is an
			// instanced sub-object child (reattached by ReattachQuestInstancedChildren -> ConsumedChildKeys). The cross-check
			// only applies to the latter; InnerGraph edges are handled by the graph-level spawn and must be skipped.
			const bool bInstancedChild = !E.Type.Contains(TEXT("contains(InnerGraph)"));
			if (bInstancedChild && !ConsumedChildKeys.Contains(E.To))
				Warnings.Add(FString::Printf(TEXT("contains edge child '%s' was NOT reattached by the property walk "
					"(edge/property asymmetry)"), *E.To));
			continue;
		}

		UEdGraphNode* const* FromNode = NodeByKey.Find(E.From);
		UEdGraphNode* const* ToNode = NodeByKey.Find(E.To);
		UEdGraphPin* SourcePin = FromNode ? ResolveQuestSourcePin(*FromNode, E.Type) : nullptr;
		UEdGraphPin* DestPin = SourcePin && ToNode ? ResolveQuestDestPin(*ToNode, SourcePin->PinType.PinCategory, E.Type) : nullptr;
		FString Reason;
		if (!QuestTopology::Connect(SourcePin, DestPin, Reason))
		{
			Error = FString::Printf(TEXT("Cannot connect %s %s %s: %s"), *E.From, *E.Type, *E.To, *Reason);
			return false;
		}
		UE_LOG(LogSimpleQuestResolver, Verbose, TEXT("ImportQuestline: wired [%s] %s(%s) -> [%s] %s(%s)"),
			*E.From,
			*SourcePin->PinName.ToString(),
			*SourcePin->PinType.PinCategory.ToString(),
			*E.To,
			*DestPin->PinName.ToString(),
			*DestPin->PinType.PinCategory.ToString());
	}
	return true;
}


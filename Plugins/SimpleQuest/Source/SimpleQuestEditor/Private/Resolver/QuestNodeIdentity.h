// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

// The one walk that reads a questline graph's node IDENTITY, recursing through container inner graphs. Both directions of
// the data pipeline need it: export writes each node's key into its rows, and in-place re-import matches incoming rows back
// onto the nodes that already exist. Keeping a single walker means the two directions can never disagree about which node a
// key refers to.

#include "CoreMinimal.h"
#include "Resolver/QuestDataBundle.h"
#include "Templates/Function.h"

class FProperty;
class FQuestlineGraphTraversalPolicy;
class UObject;
class UEdGraph;
class UQuestlineNodeBase;

/**
 * Collect node identity from a graph and every container inner graph beneath it.
 * @param EdGraph              Graph to walk; null is a no-op.
 * @param OutSourceKeyByGuid   GUID -> the studio-authored key the node was imported under. Only nodes that carry one appear.
 * @param OutNodeByGuid        GUID -> node.
 * @param OutGraphCellByGuid   Optional. GUID -> the graph level the node sits in: "root", else the owning container's key.
 * @param GraphCell            The level being walked. Callers use the default; recursion supplies the container's key.
 */
void CollectQuestNodeIdentity(
	const UEdGraph* EdGraph,
	TMap<FString, FString>& OutSourceKeyByGuid,
	TMap<FString, const UQuestlineNodeBase*>& OutNodeByGuid,
	TMap<FString, FString>* OutGraphCellByGuid = nullptr,
	const FString& GraphCell = TEXT("root"));

/** The key a node is addressed by: its studio-authored key when it has one, else its GUID. Mirrors how rows are keyed. */
FString QuestNodeIdentityKey(const FString& Guid, const TMap<FString, FString>& SourceKeyByGuid);

/**
 * Index every node under BOTH names a source can legitimately address it by: its GUID and, when it has one, its
 * studio-authored key. Which name a source uses depends on how that source was produced, not on the node - a canonical
 * export writes GUID keys for every node, while a studio's own file writes semantic ones.
 * A key claimed by more than one node, or a node claimed by more than one key, is AMBIGUOUS: it is reported and left out
 * of the index entirely, so a caller refuses rather than picking a winner by hash order.
 */
void BuildQuestNodeKeyIndex(
	const TMap<FString, FString>& SourceKeyByGuid,
	const TArray<FString>& AllGuids,
	TMap<FString, FString>& OutGuidByKey,
	TArray<FString>& OutAmbiguousKeys);

/** Resolve a graph-level name to the one namespace: "root" stays "root", any other spelling resolves to the owning node's GUID. */
FString ResolveQuestLevelToGuid(const FString& LevelName, const TMap<FString, FString>& GuidByKey);

/**
 * True when a property's value(s) are Instanced UObjects - the shapes that must explode to child rows rather than
 * serialize as a dangling object path. Recurses array inners, map values and struct fields, so container-wrapped instanced
 * data (e.g. TMap<FGameplayTag, FQuestRewardSet> wrapping an instanced array) classifies correctly.
 */
bool IsQuestInstancedBearing(const FProperty* Prop);

/**
 * One child the instanced walk found. Two shapes, because two things are authored in place: a UObject subobject
 * (a reward) and the contents of a struct - an FInstancedStruct's (a generic reward's payload) or a plain struct that
 * carries instanced children (one outcome's reward set in the questline's map). Carried in one descriptor rather
 * than walked twice, so a consumer cannot learn about one kind and silently ignore the other - which for the planner
 * would read as "the source describes children this owner does not have" and report deletions.
 */
struct FQuestInstancedChild
{
	const UObject* Object = nullptr;             // set when the child is a subobject
	const UScriptStruct* StructType = nullptr;   // set, with Memory, when the child is a struct's contents
	const void* Memory = nullptr;

	bool IsStruct() const { return StructType != nullptr; }

	/** The reflection layout to resolve this child's property names against, whichever shape it is. */
	const UStruct* Layout() const { return IsStruct() ? static_cast<const UStruct*>(StructType) : (Object ? Object->GetClass() : nullptr); }

	/** Short type name for the type cell and for diagnostics - "class" for objects, "struct" for struct contents. */
	FString TypeName() const { return IsStruct() ? StructType->GetName() : (Object ? Object->GetClass()->GetName() : FString()); }
};

/**
 * Visit every instanced child reachable from Prop, deriving the SAME key the writer emits for it. ONE level: a child's own
 * instanced properties are the caller's to descend, which is what lets the export and the planner do different things at
 * each level while agreeing exactly on names.
 * Both directions walk this - the export to emit a row per child, the planner to find the live child a row refers to.
 * A key derived two ways is a key that eventually disagrees, and a child addressed by a name nobody else uses is a child
 * that silently disappears.
 * 
 * @param PathPrefix  the property path so far, relative to OwnerKey (e.g. "Rewards" for a node's reward array, or
 *                    "QuestlineRewards[<key>]" for one outcome's reward set - whose own Rewards are then ITS children).
 */
void ForEachQuestInstancedChild(
	const FProperty* Prop,
	const void* ValuePtr,
	const FString& OwnerKey,
	const FString& PathPrefix,
	TFunctionRef<void(const FString& ChildKey, const FString& Path, const FQuestInstancedChild& Child, int32 ArrayOrdinal)> Visit,
	int32 ArrayOrdinal = INDEX_NONE);

/** Wire-edge verb for a source pin category. Every edge is written output->input, and the verbs read true in that direction. */
FString QuestEdgeVerb(FName PinCategory);

/**
 * Knot-collapsed wire edges leaving one node, appended to OutEdges. Every output pin's terminals via the traversal policy's
 * forward walk, so a chain of reroutes reads as the single edge it means (the zero-knot case degenerates to the direct link).
 * Uses a FRESH visited set per source pin: the walker's set is node-granular, so sharing one across pins would suppress
 * legitimate edges from later pins.
 * Shared for the same reason the child walk is: the reader that wants to know how an asset is CURRENTLY wired must derive
 * edges exactly as the writer does, or the two disagree about wiring that never changed.
 */
void CollectQuestWireEdges(const UQuestlineNodeBase* Node, const FQuestlineGraphTraversalPolicy& Policy, TArray<FQuestDataEdge>& OutEdges);

/**
 * Which wire edges would a re-import add, and which would it remove? Both sides are canonicalized through the key index
 * first: live edges are always GUID-keyed, while a source's edges carry whatever keys that source uses, so comparing them
 * raw reports every unchanged edge as both an addition AND a removal.
 * 'contains' edges are ignored - an inner-graph membership is covered by the graph-level comparison, and an instanced
 * child by the child diff, so including them here would double-report.
 * An endpoint naming no known node passes through unresolved, which correctly makes an edge touching a to-be-created node
 * an addition rather than a match.
 */
void CompareQuestEdges(
	const TArray<FQuestDataEdge>& Incoming,
    const TArray<FQuestDataEdge>& Live,
    const TMap<FString, FString>& GuidByKey,
    const TMap<FString, const UQuestlineNodeBase*>& NodeByGuid,
    TArray<FQuestDataEdge>& OutAdded,
	TArray<FQuestDataEdge>& OutRemoved);

/**
 * Keep only the removals the source speaks for, and return how many were dropped. CompareQuestEdges reports every live
 * wire the source does not carry, and a source can only be taken to mean "remove this" where it had a way to keep it:
 *  - a list of connections speaks for every wire leaving a node the source has a row for,
 *  - a wiring column's cell speaks for that pin of that row,
 *  - an unlock_* cell speaks for the gate it makes and for the prerequisite input of the row the gate guards,
 *  - and a wire that would be left joining two different graphs once a node moves is removed whatever the source says.
 * Any other wire is left alone, so a source that shows only part of a questline never unwires the rest.
 * RowByGuid holds the row that matches each live node. LevelAfterApply answers where a node will sit once the plan is
 * applied, or an empty string when it cannot say.
 */
int32 ScopeQuestEdgeRemovals(
	const FQuestDataBundle& Bundle,
	const TMap<FString, FString>& GuidByKey,
	const TMap<FString, const UQuestlineNodeBase*>& NodeByGuid,
	const TMap<FString, const FQuestDataRow*>& RowByGuid,
	TFunctionRef<FString(const FString& Key)> LevelAfterApply,
	TArray<FQuestDataEdge>& InOutRemoved);

/** Every name a node under EdGraph answers to -> the level it sits in: "root", or the key of the Quest it is inside. */
void CollectQuestLevelsByKey(const UEdGraph* EdGraph, TMap<FString, FString>& OutLevelByKey);


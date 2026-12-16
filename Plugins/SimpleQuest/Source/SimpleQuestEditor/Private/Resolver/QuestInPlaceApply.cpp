// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Resolver/QuestInPlaceApply.h"
#include "Resolver/QuestGraphStaging.h"
#include "Graph/QuestTopology.h"

#include "Graph/QuestlineGraphSchema.h"
#include "UObject/UObjectHash.h"
#include "CoreGlobals.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraph/EdGraphSchema.h"
#include "Quests/QuestlineGraph.h"
#include "Resolver/QuestDataBundle.h"
#include "Resolver/QuestEdgeVerbs.h"
#include "Resolver/QuestGraphBuilder.h"
#include "Resolver/QuestInPlacePlanner.h"
#include "Resolver/QuestInstancedChildren.h"
#include "Resolver/QuestNodeIdentity.h"
#include "Resolver/QuestRowRestore.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "Utilities/SimpleQuestEditorUtils.h"


/**
 * Where a change lands. A path resolves to either a UObject or the contents of an FInstancedStruct nested inside one;
 * both are addressed by the same dotted paths and written through the same reflection call.
 *
 * OWNER IS KEPT SEPARATELY FROM MEMORY because undo and property notification are UOBJECT concerns and a struct has
 * neither. A write into a struct still has to mark and notify the object that holds it, or the edit is untracked by
 * undo and invisible to the handler that would react to it.
 */
struct FQuestApplyTarget
{
	UObject* Owner = nullptr;
	const UStruct* Layout = nullptr;
	void* Memory = nullptr;

	bool IsStructContents() const { return Memory != static_cast<const void*>(Owner); }
};

static void CollectApplyTargets(UObject* Owner, const UStruct* Layout, void* Container,
	const FString& OwnerKey, const FString& PathPrefix, TMap<FString, FQuestApplyTarget>& OutByPath)
{
	if (!Owner || !Layout || !Container) return;

	OutByPath.Add(PathPrefix, FQuestApplyTarget{ Owner, Layout, Container });
	for (TFieldIterator<FProperty> It(Layout); It; ++It)
	{
		FProperty* Prop = *It;
		if (!Prop->HasAnyPropertyFlags(CPF_Edit) || Prop->HasAnyPropertyFlags(CPF_Transient | CPF_EditConst)) continue;
		if (!IsQuestInstancedBearing(Prop)) continue;

		ForEachQuestInstancedChild(Prop, Prop->ContainerPtrToValuePtr<void>(Container), OwnerKey, Prop->GetName(),
		[&OutByPath, &PathPrefix, Owner](const FString& ChildKey, const FString& Path, const FQuestInstancedChild& Child, int32 ArrayOrdinal)
		{
			// A nested child's path reads from the top-level owner down - the parent's path, then this child's under
			// it - which is the spelling the planner records and this map is looked up by.
			const FString FullPath = PathPrefix.IsEmpty() ? Path : PathPrefix + TEXT(".") + Path;

			// A struct child's OWNER stays the object we are already inside - it is the thing undo and notification
			// have to reach. Only the layout and the memory descend.
			if (Child.IsStruct())
			{
				CollectApplyTargets(Owner, Child.StructType, const_cast<void*>(Child.Memory), ChildKey, FullPath, OutByPath);
				return;
			}
			UObject* ChildObject = const_cast<UObject*>(Child.Object);
			CollectApplyTargets(ChildObject, ChildObject->GetClass(), ChildObject, ChildKey, FullPath, OutByPath);
		});
	}
}

/**
 * Which target owns this change, and under what property name? LONGEST matching path wins, and the candidate must
 * actually have a property by the remaining name - that pair of conditions is what makes this safe without parsing a
 * path whose segments can contain dots and brackets of their own.
 */
static const FQuestApplyTarget* FindApplyTarget(const TMap<FString, FQuestApplyTarget>& ByPath, const FString& ChangePath,
	FString& OutPropertyName)
{
	const FQuestApplyTarget* Best = nullptr;
	int32 BestLen = -1;
	for (const TPair<FString, FQuestApplyTarget>& Pair : ByPath)
	{
		FString Remainder;
		if (Pair.Key.IsEmpty())                              { Remainder = ChangePath; }
		else if (ChangePath.StartsWith(Pair.Key + TEXT("."))) { Remainder = ChangePath.RightChop(Pair.Key.Len() + 1); }
		else                                                  { continue; }

		if (Remainder.IsEmpty() || Pair.Key.Len() <= BestLen) continue;
		if (Pair.Value.Layout->FindPropertyByName(FName(*Remainder)))
		{
			Best = &Pair.Value;
			BestLen = Pair.Key.Len();
			OutPropertyName = Remainder;
		}
	}
	return Best;
}

int32 ApplyQuestChangesToObject(UObject* Owner, const FString& OwnerKey, const TArray<FQuestPropertyChange>& Changes,
	TArray<FString>& OutSkipped, const UQuestlineGraph* CompiledSource)
{
	if (!Owner) return 0;

	TMap<FString, FQuestApplyTarget> ByPath;
	CollectApplyTargets(Owner, Owner->GetClass(), Owner, OwnerKey, FString(), ByPath);

	int32 Written = 0;
	
	// (object, property) pairs to notify once every write has landed. Collected rather than fired inline because a handler
	// is free to reconstruct the node it belongs to - rebuilding pins is exactly what one of them does - and doing that
	// midway through a loop still writing to those same objects is a hazard with no upside.
	TArray<TPair<UObject*, FProperty*>> PendingNotifies;
	
	for (const FQuestPropertyChange& Change : Changes)
	{
		FString PropertyName;
		const FQuestApplyTarget* Target = FindApplyTarget(ByPath, Change.Property, PropertyName);
		if (!Target)
		{
			OutSkipped.Add(FString::Printf(TEXT("'%s' names no property reachable from '%s'"), *Change.Property, *OwnerKey));
			continue;
		}
		FProperty* Prop = Target->Layout->FindPropertyByName(FName(*PropertyName));
		if (!Prop)
		{
			OutSkipped.Add(FString::Printf(TEXT("'%s' resolved to no property"), *Change.Property));
			continue;
		}

		const bool bQuestline = !Target->IsStructContents() && Target->Owner && Target->Owner->IsA<UQuestlineGraph>();
		if (const auto* Reason = FQuestPropertyChange::WriteRestriction(bQuestline, PropertyName))
		{
			OutSkipped.AddUnique(Reason);
			continue;
		}

		if (const auto* ContentNode = Cast<UQuestlineNode_ContentBase>(Target->Owner);
			ContentNode && !Target->IsStructContents() && Prop->GetFName() == GET_MEMBER_NAME_CHECKED(UQuestlineNode_ContentBase, NodeLabel))
		{
			FText Label;
			FText Error;
			if (RestoreQuestCell(Prop, &Label, Change.IncomingValue)
				&& !ContentNode->IsLabelAvailableForSource(Label.ToString(), Error, CompiledSource))
			{
				OutSkipped.Add(Error.ToString());
				continue;
			}
		}

		// Modify the OWNING OBJECT even when the write lands in a struct inside it - undo records objects, and a struct
		// has nothing of its own to record.
		if (!CompiledSource)
		{
			Target->Owner->Modify();
			Target->Owner->PreEditChange(Prop);
		}
		if (!RestoreQuestCell(Prop, Prop->ContainerPtrToValuePtr<void>(Target->Memory), Change.IncomingValue))
		{
			OutSkipped.Add(FString::Printf(TEXT("'%s' could not be written to '%s' - the value does not fit that property"),
				*Change.Property, *OwnerKey));
			continue;
		}
		if (!CompiledSource) PendingNotifies.Emplace(Target->Owner, Prop);
		++Written;
	}

	// TELL EACH OBJECT WHAT CHANGED. Modify() records the write for undo; it does not tell the object anything. A node
	// reacts to its own properties in PostEditChangeProperty - UQuestlineNode_Entry rebuilds its deactivation pins there -
	// so a write that skips this leaves the property saying one thing and the node saying another, until some unrelated
	// later edit silently reconciles the two. That is worse than not writing at all: the plan reported success.
	// Per-PROPERTY rather than a bare PostEditChange(), because those handlers match on GetPropertyName() and a
	// property-less event reports NAME_None, which matches nothing and would look like this fix had been applied.
	for (const TPair<UObject*, FProperty*>& Notify : PendingNotifies)
	{
		FPropertyChangedEvent ChangedEvent(Notify.Value, EPropertyChangeType::ValueSet);
		Notify.Key->PostEditChangeProperty(ChangedEvent);
	}

	return Written;
}

/**
 * The graph a level names: "root" is the questline's own graph, anything else names a container node whose inner graph
 * it is. Null means the level names nothing reachable - the planner refuses genuinely unreachable levels, so a null here
 * means either the asset moved under us or the container is itself a create that has not spawned yet.
 */
static UEdGraph* ResolveLevelGraph(UQuestlineGraph& Target, const FString& Level, const TMap<FString, UEdGraphNode*>& NodeByKey)
{
	if (Level.IsEmpty() || Level == TEXT("root")) { return Target.QuestlineEdGraph; }
	if (UEdGraphNode* const* Found = NodeByKey.Find(Level))
	{
		if (UQuestlineNode_Quest* Quest = Cast<UQuestlineNode_Quest>(*Found)) { return Quest->GetInnerGraph(); }
	}
	return nullptr;
}

static UEdGraphPin* ResolvePlannedOutput(UEdGraphNode* Node, const FQuestDataEdge& Edge)
{
	if (!Edge.EntrySignalGuid.IsValid()) return ResolveQuestSourcePin(Node, Edge.Type);

	const auto* Entry = Cast<UQuestlineNode_Entry>(Node);
	if (!Entry || !Entry->HasConsistentSignalPinOwners()) return nullptr;
	auto** Match = Node->Pins.FindByPredicate([&Edge, Entry](const UEdGraphPin* Pin)
	{
		return Pin && Pin->PersistentGuid == Edge.EntrySignalGuid && Entry->FindExposedSignal(*Pin);
	});
	return Match ? *Match : nullptr;
}

static const UEdGraph* FindReadOnlyQuestLevel(const UEdGraph* Level)
{
	while (Level)
	{
		if (!Level->bEditable) return Level;
		const auto* Container = Cast<UQuestlineNode_Quest>(Level->GetOuter());
		Level = Container ? Container->GetGraph() : nullptr;
	}
	return nullptr;
}

static const UEdGraph* FindReadOnlyQuestContents(const UEdGraph* Level)
{
	if (!Level || !Level->bEditable) return Level;
	for (const UEdGraphNode* Node : Level->Nodes)
	{
		if (const auto* Container = Cast<UQuestlineNode_Quest>(Node))
		{
			if (const UEdGraph* ReadOnly = FindReadOnlyQuestContents(Container->GetInnerGraph())) return ReadOnly;
		}
	}
	return nullptr;
}

static const UEdGraph* FindReadOnlyApplyTarget(UQuestlineGraph& Target, const FQuestInPlacePlan& Plan,
	const TMap<FString, UEdGraphNode*>& NodeByKey, const FQuestApplyOptions& Options)
{
	if (const UEdGraph* Root = FindReadOnlyQuestLevel(Target.QuestlineEdGraph)) return Root;

	for (const FQuestNodePlanEntry& Entry : Plan.Entries)
	{
		const bool bDelete = Entry.Action == EQuestNodePlanAction::Orphan && Options.bDeleteOrphanedNodes;
		if (Entry.Action == EQuestNodePlanAction::Create || Entry.bMoved)
		{
			if (const UEdGraph* ReadOnly = FindReadOnlyQuestLevel(ResolveLevelGraph(Target, Entry.GraphCell, NodeByKey)))
				return ReadOnly;
		}
		if (!bDelete && !Entry.bMoved && Entry.Changes.IsEmpty()) continue;
		const UEdGraphNode* Node = NodeByKey.FindRef(Entry.Guid);
		if (!Node) continue;
		if (const UEdGraph* ReadOnly = FindReadOnlyQuestLevel(Node->GetGraph())) return ReadOnly;
		if (bDelete || Entry.bMoved)
		{
			if (const auto* Container = Cast<UQuestlineNode_Quest>(Node))
			{
				if (const UEdGraph* ReadOnly = FindReadOnlyQuestContents(Container->GetInnerGraph())) return ReadOnly;
			}
		}
	}

	for (const auto* Edges : { &Plan.AddedEdges, &Plan.RemovedEdges })
	{
		for (const FQuestDataEdge& Edge : *Edges)
		{
			for (const auto* Key : { &Edge.From, &Edge.To })
			{
				const UEdGraphNode* Node = NodeByKey.FindRef(*Key);
				if (const UEdGraph* ReadOnly = FindReadOnlyQuestLevel(Node ? Node->GetGraph() : nullptr)) return ReadOnly;
			}
		}
	}
	return nullptr;
}

static void ApplyQuestPlanToGraph(UQuestlineGraph& Target, const FQuestInPlacePlan& Plan, const FQuestDataBundle& Bundle,
	const TMap<FString, const FQuestDataRow*>& NodeRowsByKey, FQuestApplyResult& OutResult, const FQuestApplyOptions& Options,
	const UQuestlineGraph* CompiledSource = nullptr)
{
	// A plan carrying refusals or contested keys is untrustworthy in ANY part - those say the planner could not describe
	// the source, not merely that one row is odd. Acting on the rest would be acting on a description known to be wrong.
	if (!Plan.Refusals.IsEmpty() || !Plan.AmbiguousKeys.IsEmpty())
	{
		OutResult.bRefused = true;
		return;
	}

	// Existing nodes, addressed the way rows address them AND by GUID, since a source may use either spelling.
	TMap<FString, FString> SourceKeyByGuid;
	TMap<FString, const UQuestlineNodeBase*> NodeByGuid;
	CollectQuestNodeIdentity(Target.QuestlineEdGraph, SourceKeyByGuid, NodeByGuid);
	TMap<FString, UEdGraphNode*> NodeByKey;
	for (const TPair<FString, const UQuestlineNodeBase*>& Pair : NodeByGuid)
	{
		UEdGraphNode* Node = const_cast<UQuestlineNodeBase*>(Pair.Value);
		NodeByKey.Add(QuestNodeIdentityKey(Pair.Key, SourceKeyByGuid), Node);
		NodeByKey.Add(Pair.Key, Node);
	}
	if (const UEdGraph* ReadOnly = FindReadOnlyApplyTarget(Target, Plan, NodeByKey, Options))
	{
		OutResult.bRefused = true;
		OutResult.Skipped.Add(FString::Printf(TEXT("Graph '%s' is read-only. No changes were applied."), *ReadOnly->GetPathName()));
		return;
	}

	// Record the questline for undo. The actual edits below mark it dirty.
	if (!CompiledSource)
	{
		OutResult.bAuthorEditStarted = true;
		Target.Modify(false);
	}

	// Shared by the create and move passes, consumed by the single pin-refresh below. Declared out here because a move
	// can land in a container a create just made, and both have to reach the same refresh.
	TMap<FString, UEdGraphNode*> ChangedNodes;
	TSet<UEdGraph*> ChangedLevels;
	TArray<FString> SpawnWarnings;

	// CREATE before anything else: a container has to exist before nodes inside it, and wiring will reference new nodes.
	{
		TArray<const FQuestNodePlanEntry*> Pending;
		TSet<FString> LevelsWithAuthoredEntry;
		for (const FQuestNodePlanEntry& Entry : Plan.Entries)
		{
			if (Entry.Action == EQuestNodePlanAction::Create) { Pending.Add(&Entry); }
			if (Entry.Action != EQuestNodePlanAction::Create && !Entry.bMoved) continue;
			const UClass* Class = ResolveQuestBundleClass(Entry.ClassName);
			if (Class && Class->IsChildOf<UQuestlineNode_Entry>()) LevelsWithAuthoredEntry.Add(Entry.GraphCell);
		}

		TSet<FString> Consumed;

		// A source may declare a container AND its contents, so one create's level can be another create. Spawn whatever
		// is reachable and repeat while anything moved; the planner already refuses genuinely unreachable levels, so this
		// settles in a pass or two. Anything still pending is REPORTED rather than dropped - a create that quietly does
		// not happen is the failure mode this whole arc exists to prevent.
		bool bProgress = true;
		while (bProgress && Pending.Num() > 0)
		{
			bProgress = false;
			for (int32 Idx = Pending.Num() - 1; Idx >= 0; --Idx)
			{
				const FQuestNodePlanEntry& Entry = *Pending[Idx];
				UEdGraph* Level = ResolveLevelGraph(Target, Entry.GraphCell, NodeByKey);
				if (!Level) { continue; }

				const FQuestDataRow* const* Row = NodeRowsByKey.Find(Entry.Key);
				if (!Row || !*Row)
				{
					OutResult.Skipped.Add(FString::Printf(TEXT("create '%s' has no row in the source"), *Entry.Key));
				}
				else
				{
					if (!CompiledSource) Level->Modify();
					if (UEdGraphNode* Node = SpawnQuestNodeFromRow(Level, **Row, Bundle, NodeByKey, Consumed, SpawnWarnings))
					{
						if (auto* Container = Cast<UQuestlineNode_Quest>(Node); Container && LevelsWithAuthoredEntry.Contains(Entry.Key))
						{
							ClearQuestGraphDefaults(Container->GetInnerGraph());
						}
						ChangedNodes.Add(Entry.Key, Node);
						ChangedLevels.Add(Level);
						++OutResult.EntitiesCreated;
					}
					else
					{
						OutResult.Skipped.Add(FString::Printf(TEXT("create '%s' could not be spawned"), *Entry.Key));
					}
				}
				Pending.RemoveAt(Idx);
				bProgress = true;
			}
		}
		for (const FQuestNodePlanEntry* Entry : Pending)
		{
			OutResult.Skipped.Add(FString::Printf(TEXT("create '%s' sits in level '%s', which never became reachable"),
				*Entry->Key, *Entry->GraphCell));
		}
	}

	// MOVE, after creation so a destination container this same source declares already exists, and before wiring so the
	// delta pass sees final placement. A move is a REPARENT, not a rebuild - the node keeps its identity, properties,
	// position, and, if it is a container, its inner graph and everything in it, because CreateInnerGraph outers that
	// graph to the NODE. Engine precedent: FBlueprintEditor::CollapseNodesIntoGraph.
	// Links are deliberately left alone. A source that relocates a node also restates its wiring, so the plan's edge
	// deltas already describe the post-move topology and the wiring pass below is what applies them.
	{
		for (const FQuestNodePlanEntry& Entry : Plan.Entries)
		{
			if (Entry.Action != EQuestNodePlanAction::Update || !Entry.bMoved) { continue; }

			UEdGraphNode* Node = NodeByKey.FindRef(Entry.Guid);
			UEdGraph* Dest = ResolveLevelGraph(Target, Entry.GraphCell, NodeByKey);
			UEdGraph* Source = Node ? Node->GetGraph() : nullptr;
			if (!Source || !Dest || Dest->IsIn(Node))
			{
				OutResult.bRefused = true;
				OutResult.Skipped.Add(FString::Printf(TEXT("Cannot move '%s' to '%s': the destination must be a reachable container outside the node being moved."),
					*Entry.Key, *Entry.GraphCell));
				return;
			}

			if (Source == Dest) { continue; }   // the plan and the graph already agree; nothing to relocate

			// Modify all three before touching anything: the two node arrays change, and the node's outer changes.
			if (!CompiledSource) Source->Modify();
			if (!CompiledSource) Dest->Modify();
			if (!CompiledSource) Node->Modify();
			Source->Nodes.Remove(Node);
			Dest->Nodes.Add(Node);
			Node->Rename(nullptr, Dest);
			++OutResult.NodesMoved;
			ChangedLevels.Add(Source);
			ChangedLevels.Add(Dest);
		}
	}

	if (!SpawnWarnings.IsEmpty())
	{
		OutResult.bRefused = true;
		OutResult.Skipped.Append(SpawnWarnings);
		return;
	}

	// Remove old wires while their Entry pins still describe the original graph.
	{
		for (const FQuestDataEdge& Edge : Plan.RemovedEdges)
		{
			UEdGraphNode* const* FromNode = NodeByKey.Find(Edge.From);
			UEdGraphNode* const* ToNode   = NodeByKey.Find(Edge.To);
			if (!FromNode || !ToNode)
			{
				OutResult.bRefused = true;
				OutResult.Skipped.Add(FString::Printf(TEXT("Cannot remove wire %s -> %s: endpoint missing."), *Edge.From, *Edge.To));
				return;
			}

			UEdGraphPin* SourcePin = ResolvePlannedOutput(*FromNode, Edge);
			if (!SourcePin)
			{
				OutResult.bRefused = true;
				OutResult.Skipped.Add(FString::Printf(TEXT("Cannot remove wire %s %s %s: output is unavailable."),
					*Edge.From, *Edge.Type, *Edge.To));
				return;
			}

			// Break it ONLY when a direct link is what is actually there. The plan's edges are knot-collapsed, so this
			// relationship may run through reroute knots that fan out to other targets as well - breaking the first hop
			// would remove those relationships too, and deleting the chain would destroy routing placed deliberately.
			// Neither is derivable from the data, so a knot-routed removal is reported instead of guessed at.
		UEdGraphPin* LinkedTarget = ResolveQuestInput(**ToNode, SourcePin->PinType.PinCategory, Edge.Type,
			EQuestInputUse::Disconnect, SourcePin);
		if (!LinkedTarget)
			{
				OutResult.bRefused = true;
				OutResult.Skipped.Add(FString::Printf(TEXT("Cannot remove wire %s %s %s through a reroute. Edit the reroute in the graph first."),
					*Edge.From, *Edge.Type, *Edge.To));
				return;
			}
			if (!CompiledSource) (*FromNode)->Modify();
			if (!CompiledSource) (*ToNode)->Modify();
			SourcePin->BreakLinkTo(LinkedTarget);
			++OutResult.EdgesChanged;
		}

	}

	// Delete orphaned nodes only when explicitly permitted. This is the one operation here that destroys authored work, so
	// it is opt-in twice: the plan reports an orphan whatever the setting, and removal happens only if asked. The plan has
	// already scoped orphans to levels the source DECLARES - a source describing one container says nothing about the
	// rest of the asset - and this honours that scoping rather than re-deriving it, which is where it would drift.
	if (Options.bDeleteOrphanedNodes)
	{
		for (const FQuestNodePlanEntry& Entry : Plan.Entries)
		{
			if (Entry.Action != EQuestNodePlanAction::Orphan) { continue; }

			UEdGraphNode* Node = NodeByKey.FindRef(Entry.Guid);
			if (!Node) { OutResult.Skipped.Add(FString::Printf(TEXT("orphan '%s' no longer resolves to a node"), *Entry.Key)); continue; }

			// A container carries its inner graph, so removing one takes everything inside it - nodes the plan counted as
			// UNTOUCHED rather than as orphans. Deleting a container by hand behaves the same way, so this is not refused,
			// but the blast radius has to be stated: a destructive step that under-reports what it removed is worse than
			// one that refuses.
			if (const UQuestlineNode_Quest* Quest = Cast<UQuestlineNode_Quest>(Node))
			{
				if (const UEdGraph* Inner = Quest->GetInnerGraph())
				{
					if (Inner->Nodes.Num() > 0)
					{
						OutResult.Skipped.Add(FString::Printf(TEXT("deleting container '%s' also removed %d node(s) inside it"),
							*Entry.Key, Inner->Nodes.Num()));
					}
				}
			}

			UEdGraph* OwningGraph = Node->GetGraph();
			if (!OwningGraph) { OutResult.Skipped.Add(FString::Printf(TEXT("orphan '%s' has no owning graph"), *Entry.Key)); continue; }

			if (!CompiledSource) OwningGraph->Modify();
			if (!CompiledSource) Node->Modify();
			Node->BreakAllNodeLinks();
			OwningGraph->RemoveNode(Node);
			++OutResult.EntitiesDeleted;
		}
	}

	for (const FQuestNodePlanEntry& Entry : Plan.Entries)
	{
		if (Entry.Action == EQuestNodePlanAction::Create) { continue; }   // already handled by the creation pass above
		if (Entry.Action == EQuestNodePlanAction::Orphan)
		{
			// Deferred only when deletion is not permitted. When it is, the deletion pass owns these - counting them here
			// as well would report the same node as both removed and left alone.
			if (!Options.bDeleteOrphanedNodes) { ++OutResult.EntriesDeferred; }
			continue;
		}
		if (Entry.Action != EQuestNodePlanAction::Update) { ++OutResult.EntriesDeferred; continue; }
		if (Entry.Changes.IsEmpty()) continue;

		UObject* Object = Entry.bIsQuestlineSelf ? static_cast<UObject*>(&Target) : NodeByKey.FindRef(Entry.Guid);
		if (!Object)
		{
			OutResult.Skipped.Add(FString::Printf(TEXT("entry '%s' no longer resolves to an object"), *Entry.Key));
			OutResult.bRefused = true;
			return;
		}

		// CHILD TOPOLOGY BEFORE VALUES. ApplyQuestChangesToObject writes into objects that already exist; a change whose
		// Kind is ChildAdded names one that does not yet, and ChildRemoved names one that should stop existing.
		// Neither is a property write, which is why Kind was ignored here and those changes were planned, displayed,
		// and silently never performed.
		// Reconcile authored membership while retaining matching children and their values. The value changes below
		// are the only writes to retained objects, so Preserve and Reset still mean what the plan showed.
		const bool bChildTopologyChanged = Entry.Changes.ContainsByPredicate([](const FQuestPropertyChange& C)
		{
			return C.Kind != EQuestPropertyChangeKind::Edit;
		});
		if (bChildTopologyChanged)
		{
			if (!CompiledSource) Object->Modify();
			TSet<FString> Consumed;
			TArray<FString> ChildWarnings;
			ReattachQuestInstancedChildren(Object, Entry.Key, Bundle, Consumed, ChildWarnings, EQuestChildImportMode::Reconcile);
			if (!ChildWarnings.IsEmpty())
			{
				OutResult.bRefused = true;
				OutResult.Skipped.Append(ChildWarnings);
				return;
			}
			++OutResult.PropertiesWritten;   // the rebuild IS a write; counting zero would report a no-op run
		}

		// ONLY Edit changes are property writes. A topology change was already performed by the rebuild above, and
		// passing it here asks ApplyQuestChangesToObject to resolve a path naming a child the rebuild just created or
		// destroyed - which it correctly cannot, and reports as "names no property reachable". The change is not
		// unreachable; it was never a property write in the first place.
		// A protected field is a reported difference, never a promised write.
		TArray<FQuestPropertyChange> ValueChanges = Entry.Changes.FilterByPredicate([&](const FQuestPropertyChange& C)
		{
			if (C.Kind != EQuestPropertyChangeKind::Edit) return false;
			if (const auto* Reason = FQuestPropertyChange::WriteRestriction(Entry.bIsQuestlineSelf, C.Property))
			{
				OutResult.Skipped.AddUnique(Reason);
				return false;
			}
			return true;
		});
		const int32 Written = ApplyQuestChangesToObject(Object, Entry.Key, ValueChanges, OutResult.Skipped, CompiledSource);
		OutResult.PropertiesWritten += Written;
		if (Written != ValueChanges.Num())
		{
			OutResult.bRefused = true;
			return;
		}
		if (Written || bChildTopologyChanged)
			if (auto* Node = Cast<UEdGraphNode>(Object)) ChangedNodes.Add(Entry.Key, Node);
	}

	// Reconcile the authored shape once, after removing obsolete links and before making new ones.
	// Creation, preview and update all use the node's own AllocateDefaultPins and matching rules.
	if (!ChangedNodes.IsEmpty()) RefreshQuestNodePins(Bundle, NodeRowsByKey, ChangedNodes, SpawnWarnings);

	// A partial source can move a node that still has neighbours on an undeclared level.
	for (const FQuestNodePlanEntry& Entry : Plan.Entries)
	{
		if (!Entry.bMoved && Entry.Action != EQuestNodePlanAction::Create) continue;
		const UEdGraphNode* Node = NodeByKey.FindRef(Entry.bMoved ? Entry.Guid : Entry.Key);
		if (!Node || !Node->GetGraph()) continue;
		const UEdGraph* Graph = Node->GetGraph();
		if (Node->IsA<UQuestlineNode_Entry>())
		{
			TArray<UQuestlineNode_Entry*> Entries;
			Graph->GetNodesOfClass(Entries);
			if (Entries.Num() > 1)
			{
				OutResult.bRefused = true;
				OutResult.Skipped.Add(FString::Printf(TEXT("Entry '%s' would leave two Entry nodes in level '%s'. Reuse the original key or explicitly replace the original Entry."),
					*Entry.Key, *Entry.GraphLabel));
				return;
			}
		}
		if (!Entry.bMoved) continue;
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin && Pin->LinkedTo.ContainsByPredicate([Graph](const UEdGraphPin* Linked)
			{
				return Linked && Linked->GetOwningNode()->GetGraph() != Graph;
			}))
			{
				OutResult.bRefused = true;
				OutResult.Skipped.Add(FString::Printf(TEXT("Moving '%s' to '%s' would leave a wire across graph levels. Include the connected level and update its wires too."),
					*Entry.Label, *Entry.GraphLabel));
				return;
			}
		}
	}

	// Child membership changes the owning container's derived outputs. Let each graph
	// publish that change after old links are detached and before resolving new links.
	// Rebuild the projection of every edited level, including property-only
	// changes. No edit notification is needed to derive a container's outputs.
	if (CompiledSource)
		for (const auto& Pair : ChangedNodes)
			if (Pair.Value) ChangedLevels.Add(Pair.Value->GetGraph());
	for (UEdGraph* Level : ChangedLevels)
	{
		if (!IsValid(Level) || Level == Target.QuestlineEdGraph) continue;
		if (!CompiledSource) Level->NotifyGraphChanged();
		else if (auto* Container = Cast<UQuestlineNode_Quest>(Level->GetOuter()))
			Container->RebuildOutcomePinsFromInnerGraph();
	}

	// Add after property writes, when Entry exposes the pins from the source.
	{
		for (const FQuestDataEdge& Edge : Plan.AddedEdges)
		{
			UEdGraphNode* const* FromNode = NodeByKey.Find(Edge.From);
			UEdGraphNode* const* ToNode   = NodeByKey.Find(Edge.To);
			UEdGraphPin* SourcePin = FromNode ? ResolvePlannedOutput(*FromNode, Edge) : nullptr;
			UEdGraphPin* DestPin = SourcePin && ToNode ? ResolveQuestDestPin(*ToNode, SourcePin->PinType.PinCategory, Edge.Type) : nullptr;
			if (!SourcePin || !DestPin)
			{
				OutResult.bRefused = true;
				OutResult.Skipped.Add(FString::Printf(TEXT("Cannot connect %s %s %s: an endpoint or pin is unavailable after Apply."),
					*Edge.From, *Edge.Type, *Edge.To));
				return;
			}
			if (SourcePin->LinkedTo.Contains(DestPin)) continue;

			FString Reason;
			if (!QuestTopology::Connect(SourcePin, DestPin, Reason))
			{
				OutResult.bRefused = true;
				OutResult.Skipped.Add(FString::Printf(TEXT("Cannot connect %s %s %s: %s"),
					*Edge.From, *Edge.Type, *Edge.To, *Reason));
				return;
			}
			++OutResult.EdgesChanged;
		}
	}

}

// Only run the structural simulation over implementations owned by this module.
// Unknown editor hooks (including PostDuplicate and ReconstructNode) may mutate
// other assets even when their object lives in a transient package.
static bool CanStageStructure(const UQuestlineGraph& Target, const FQuestDataBundle& Bundle)
{
	const auto Owned = [](const UClass& Type)
	{
		return Type.GetOutermost() == UQuestlineGraph::StaticClass()->GetOutermost()
			|| Type.GetOutermost() == UQuestlineNodeBase::StaticClass()->GetOutermost()
			|| Type.GetOutermost() == UEdGraph::StaticClass()->GetOutermost()
			|| Type.GetOutermost() == UObject::StaticClass()->GetOutermost();
	};
	bool Safe = Owned(*Target.GetClass());
	ForEachObjectWithOuter(&Target, [&](UObject* Object)
	{
		if (!Owned(*Object->GetClass())) Safe = false;
		if (const auto* Level = Cast<UEdGraph>(Object))
			if (Level->Schema != UQuestlineGraphSchema::StaticClass()) Safe = false;
	});
	if (!Safe) return false;
	for (const auto& Table : Bundle.TablesByType)
		for (const auto& Row : Table.Value.Rows)
			if (const auto* Class = ResolveQuestBundleClass(Row.Get(TEXT("class"))); Class && !Owned(*Class)) return false;
	return true;
}

static void VerifyQuestEdit(const UQuestlineGraph& Graph, const FQuestInPlacePlan& Plan, const FQuestDataBundle& Bundle,
	const TMap<FString, const FQuestDataRow*>& NodeRowsByKey, TArray<FString>& Errors)
{
	FQuestInPlacePlan Remaining;
	PlanQuestInPlace(Graph, Bundle, NodeRowsByKey, {}, Remaining, Plan.ImportPolicies);
	Errors.Append(Remaining.Refusals);
	auto ReportProtectedWire = [&Errors](const FQuestInPlacePlan& Owner, const FQuestDataEdge& Edge)
	{
		const auto Label = [&Owner](const FString& Key)
		{
			const FString* Name = Owner.LabelByKey.Find(Key);
			return Name ? *Name : Key;
		};
		Errors.Add(FString::Printf(TEXT("Include the affected graph level before changing '%s' %s '%s'."),
			*Label(Edge.From), *Edge.Type, *Label(Edge.To)));
	};
	for (const auto& [Id, Edge] : Plan.ProtectedEdges)
	{
		// Explicit deletion of an enclosing container includes its inner nodes.
		if (Remaining.ProtectedEdges.Contains(Id) || !Remaining.LabelByKey.Contains(Edge.From)
			|| !Remaining.LabelByKey.Contains(Edge.To)) continue;
		ReportProtectedWire(Plan, Edge);
	}
	for (const auto& [Id, Edge] : Remaining.ProtectedEdges)
	{
		if (!Plan.ProtectedEdges.Contains(Id)) ReportProtectedWire(Remaining, Edge);
	}
	for (const auto* Edges : {&Remaining.AddedEdges, &Remaining.RemovedEdges})
	{
		for (const auto& Edge : *Edges)
		{
			Errors.Add(FString::Printf(TEXT("The final graph would %s '%s' %s '%s'."),
				Edges == &Remaining.AddedEdges ? TEXT("lose the edge") : TEXT("keep an extra edge"),
				*Edge.From, *Edge.Type, *Edge.To));
		}
	}
	for (const FQuestNodePlanEntry& Entry : Remaining.Entries)
	{
		// Playing the plan twice must be a no-op for every promised edit. A partial
		// import can legitimately leave unrelated fields of the preview at defaults.
		const auto* Requested = Plan.Entries.FindByPredicate([&Entry](const auto& Item)
		{
			return Item.Key == Entry.Key;
		});
		if (Requested)
		{
			for (const auto& RemainingChange : Entry.Changes)
			{
				if (FQuestPropertyChange::WriteRestriction(Requested->bIsQuestlineSelf, RemainingChange.Property)) continue;
				if (Requested->Action == EQuestNodePlanAction::Create ||
					Requested->Changes.ContainsByPredicate([&](const auto& Edit) { return Edit.Property == RemainingChange.Property; }))
				{
					Errors.Add(FString::Printf(TEXT("The final graph would not apply '%s' on '%s'."),
						*RemainingChange.Property, *Entry.Key));
				}
			}
		}
		if (Entry.Action != EQuestNodePlanAction::Create && !Entry.bMoved) continue;
		Errors.Add(FString::Printf(TEXT("The final graph would not contain '%s' in '%s'."), *Entry.Key, *Entry.GraphCell));
	}
	if (!Remaining.AmbiguousKeys.IsEmpty()) Errors.Add(TEXT("The final graph would contain ambiguous node keys."));
}

void ApplyQuestPlan(UQuestlineGraph& Target, const FQuestInPlacePlan& Plan, const FQuestDataBundle& Bundle,
	const TMap<FString, const FQuestDataRow*>& NodeRowsByKey, FQuestApplyResult& OutResult, const FQuestApplyOptions& Options)
{
	const bool bChangesGraph = !Plan.AddedEdges.IsEmpty() || !Plan.RemovedEdges.IsEmpty()
		|| Plan.Entries.ContainsByPredicate([&Options](const FQuestNodePlanEntry& Entry)
		{
			return Entry.bMoved || !Entry.Changes.IsEmpty() || Entry.Action == EQuestNodePlanAction::Create
				|| (Entry.Action == EQuestNodePlanAction::Orphan && Options.bDeleteOrphanedNodes);
		});

	if (!bChangesGraph || !Target.QuestlineEdGraph || !Plan.Refusals.IsEmpty() || !Plan.AmbiguousKeys.IsEmpty())
	{
		if (!Plan.Refusals.IsEmpty() || !Plan.AmbiguousKeys.IsEmpty()) OutResult.bRefused = true;
		else if (!Target.QuestlineEdGraph && bChangesGraph) OutResult.bRefused = true;
		return;
	}

	if (CanStageStructure(Target, Bundle))
	{
		const auto Preview = QuestGraphStaging::Copy(Target);
		if (!Preview.IsValid() || !Preview->QuestlineEdGraph)
		{
			OutResult.bRefused = true;
			OutResult.Skipped.Add(TEXT("Cannot stage this graph for validation."));
			return;
		}
		FQuestApplyResult Simulated;
		{
			TGuardValue<ITransaction*> SuppressTransactions(GUndo, nullptr);
			ApplyQuestPlanToGraph(*Preview, Plan, Bundle, NodeRowsByKey, Simulated, Options, &Target);
		}
		if (Simulated.bRefused)
		{
			OutResult.bRefused = true;
			OutResult.Skipped = MoveTemp(Simulated.Skipped);
			return;
		}

		VerifyQuestEdit(*Preview, Plan, Bundle, NodeRowsByKey, OutResult.Skipped);
		if (!OutResult.Skipped.IsEmpty())
		{
			OutResult.bRefused = true;
			OutResult.Skipped.Append(MoveTemp(Simulated.Skipped));
			return;
		}
	}
	else if (Plan.ProtectedEdges.Num())
	{
		// A partial update cannot promise anything about wires outside the source
		// if the final pin layout depends on arbitrary code.
		const auto& Edge = Plan.ProtectedEdges.CreateConstIterator().Value();
		OutResult.bRefused = true;
		OutResult.Skipped.Add(FString::Printf(TEXT("Cannot preview extension wiring. Include the graph level containing '%s' %s '%s' before importing."),
			*Edge.From, *Edge.Type, *Edge.To));
		return;
	}

	ApplyQuestPlanToGraph(Target, Plan, Bundle, NodeRowsByKey, OutResult, Options);
	// An extension may fail partway through an edit. Refresh all actual edits,
	// including early returns, while leaving the preview and clean refusals inert.
	if (OutResult.ChangedAnything() || OutResult.RefusedDuringEdit())
		FSimpleQuestEditorUtilities::NotifyGraphAndDescendants(Target.QuestlineEdGraph);
	if (!OutResult.bRefused && OutResult.ChangedAnything())
	{
		TArray<FString> Errors;
		VerifyQuestEdit(Target, Plan, Bundle, NodeRowsByKey, Errors);
		if (Errors.Num())
		{
			OutResult.bRefused = true;
			OutResult.Skipped.Append(MoveTemp(Errors));
		}
	}
	if (OutResult.RefusedDuringEdit())
	{
		OutResult.bCompileSucceeded = false;
		OutResult.Skipped.Add(TEXT("Verification stopped during the edit. Compilation skipped. Undo the edit before retrying."));
	}
}

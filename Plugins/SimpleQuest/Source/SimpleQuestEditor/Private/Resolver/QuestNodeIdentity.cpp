// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Resolver/QuestNodeIdentity.h"
#include "QuestGraphBuilder.h"
#include "Graph/QuestTopology.h"
#include "SimpleQuestLog.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "Graph/QuestlineGraphSchema.h"
#include "Nodes/QuestlineNodeBase.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/QuestlineNode_Step.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Resolver/QuestEdgeVerbs.h"
#include "Rewards/QuestRewardBase.h"
#include "UObject/UnrealType.h"


void CollectQuestNodeIdentity(const UEdGraph* EdGraph, TMap<FString, FString>& OutSourceKeyByGuid, TMap<FString, const UQuestlineNodeBase*>& OutNodeByGuid, TMap<FString, FString>* OutGraphCellByGuid, const FString& GraphCell)
{
	if (!EdGraph) return;
	for (const UEdGraphNode* RawNode : EdGraph->Nodes)
	{
		const UQuestlineNodeBase* Node = Cast<UQuestlineNodeBase>(RawNode);
		if (!Node) continue;

		// Reroute knots are wire furniture, not entities: the writer collapses them into the wire walk and emits no row for
		// one, so no source can ever mention a knot. Collecting them here would make every knot in the asset look like a row
		// the source dropped - and under a delete-orphans policy, an apply would remove them and sever the wires through them.
		if (Node->IsPassThroughNode()) continue;

		const FString Guid = Node->QuestGuid.ToString(EGuidFormats::Digits);
		OutNodeByGuid.Add(Guid, Node);
		if (!Node->ImportSourceKey.IsEmpty())
		{
			OutSourceKeyByGuid.Add(Guid, Node->ImportSourceKey);
		}
		if (OutGraphCellByGuid)
		{
			OutGraphCellByGuid->Add(Guid, GraphCell);
		}

		if (const UQuestlineNode_Quest* QuestNode = Cast<UQuestlineNode_Quest>(Node))
		{
			// A container's inner level is named by the container's own key - the same convention the row 'graph' cell uses.
			const FString InnerCell = Node->ImportSourceKey.IsEmpty() ? Guid : Node->ImportSourceKey;
			CollectQuestNodeIdentity(QuestNode->GetInnerGraph(), OutSourceKeyByGuid, OutNodeByGuid, OutGraphCellByGuid, InnerCell);
		}
	}
}

FString QuestNodeIdentityKey(const FString& Guid, const TMap<FString, FString>& SourceKeyByGuid)
{
	const FString* Semantic = SourceKeyByGuid.Find(Guid);
	return Semantic ? *Semantic : Guid;
}

void BuildQuestNodeKeyIndex(const TMap<FString, FString>& SourceKeyByGuid, const TArray<FString>& AllGuids,	TMap<FString, FString>& OutGuidByKey, TArray<FString>& OutAmbiguousKeys)
{
	// Collect claims first, resolve after: a key is only trustworthy once every claimant is known, so a single pass that
	// wrote as it went would have to decide a collision before it could see there was one.
	TMap<FString, TArray<FString>> GuidsByName;
	for (const FString& Guid : AllGuids)
	{
		GuidsByName.FindOrAdd(Guid).AddUnique(Guid);                       // every node answers to its own GUID
		if (const FString* Semantic = SourceKeyByGuid.Find(Guid))
		{
			GuidsByName.FindOrAdd(*Semantic).AddUnique(Guid);              // ...and to the key it was imported under
		}
	}

	// One name naming two nodes: neither can be addressed by it. Report the name and drop it entirely rather than letting
	// hash order decide which node a row edits and which one it deletes.
	TSet<FString> ClaimedGuids;
	for (const TPair<FString, TArray<FString>>& Pair : GuidsByName)
	{
		if (Pair.Value.Num() != 1) { OutAmbiguousKeys.AddUnique(Pair.Key); continue; }
		OutGuidByKey.Add(Pair.Key, Pair.Value[0]);
		ClaimedGuids.Add(Pair.Value[0]);
	}
	OutAmbiguousKeys.Sort();   // deterministic reporting; the map's iteration order is not
}

FString ResolveQuestLevelToGuid(const FString& LevelName, const TMap<FString, FString>& GuidByKey)
{
	if (LevelName.IsEmpty() || LevelName == TEXT("root")) { return LevelName; }
	if (const FString* Guid = GuidByKey.Find(LevelName)) { return *Guid; }
	return LevelName;   // names no node we know - the caller decides whether that is a create or a refusal
}

FString ExportQuestChildMapKey(const FProperty& KeyProperty, const void* Key)
{
	// Child keys travel in tab-separated tables, so a map key's exported text must not carry framing characters.
	FString Exported;
	KeyProperty.ExportTextItem_Direct(Exported, Key, nullptr, nullptr, PPF_None);
	return Exported.Replace(TEXT("\t"), TEXT("\\t")).Replace(TEXT("\r"), TEXT("")).Replace(TEXT("\n"), TEXT("\\n"));
}

bool IsQuestInstancedBearing(const FProperty* Prop)
{
	if (const FObjectProperty* Obj = CastField<FObjectProperty>(Prop))
	{
		return Obj->HasAnyPropertyFlags(CPF_InstancedReference);
	}
	if (const FArrayProperty* Arr = CastField<FArrayProperty>(Prop))
	{
		return IsQuestInstancedBearing(Arr->Inner);
	}
	if (const FMapProperty* Map = CastField<FMapProperty>(Prop))
	{
		return IsQuestInstancedBearing(Map->ValueProp);
	}
	if (const FStructProperty* Struct = CastField<FStructProperty>(Prop))
	{
		// An FInstancedStruct IS a child: its contents are authored in place and carry their own type, exactly like a
		// subobject. Everything else is inspected for subobjects nested inside it (FQuestRewardSet holds an array of
		// rewards this way) - the struct itself stays a plain value.
		if (Struct->Struct == FInstancedStruct::StaticStruct())
		{
			return true;
		}
		for (TFieldIterator<FProperty> It(Struct->Struct); It; ++It)
		{
			if (IsQuestInstancedBearing(*It))
			{
				return true;
			}
		}
	}
	return false;
}

void ForEachQuestInstancedChild(
	const FProperty* Prop,
	const void* ValuePtr,
	const FString& OwnerKey,
	const FString& PathPrefix,
	TFunctionRef<void(const FString& ChildKey, const FString& Path, const FQuestInstancedChild& Child, int32 ArrayOrdinal)> Visit,
	int32 ArrayOrdinal)
{
	// A struct reached by this walk is a child in its own right. Two ways in: an FInstancedStruct's contents (a generic
	// reward's payload, typed by whatever it currently holds - an UNSET one yields nothing, for the same reason a null
	// object slot does: absence is the honest representation, and a typeless row gives import nothing to reconstruct
	// from) and a plain struct that carries instanced children (one outcome's reward set, reached as a map value). The
	// row is what gives the struct's PLAIN fields a home: a reward set's referenced RewardSets sit beside its instanced
	// Rewards, and a walk that descended only the instanced field left them nowhere - an outcome granting only sets
	// exported as nothing at all. The struct's instanced fields are the visitor's to descend, with the struct as their
	// owner, exactly as a subobject's are.
	if (const FStructProperty* AsStruct = CastField<FStructProperty>(Prop))
	{
		const UScriptStruct* Type = AsStruct->Struct;
		const void* Memory = ValuePtr;
		if (Type == FInstancedStruct::StaticStruct())
		{
			const FInstancedStruct& Inst = *static_cast<const FInstancedStruct*>(ValuePtr);
			Type = Inst.GetScriptStruct();
			Memory = Inst.GetMemory();
			if (!Type) return;
		}
		FQuestInstancedChild Child;
		Child.StructType = Type;
		Child.Memory = Memory;
		Visit(FString::Printf(TEXT("%s/%s"), *OwnerKey, *PathPrefix), PathPrefix, Child, ArrayOrdinal);
		return;
	}

	// Direct instanced object: one child. A null slot yields nothing — absence is the honest representation.
	if (const FObjectProperty* Obj = CastField<FObjectProperty>(Prop))
	{
		if (const UObject* Sub = Obj->GetObjectPropertyValue(ValuePtr))
		{
			FQuestInstancedChild Child;
			Child.Object = Sub;
			Visit(FString::Printf(TEXT("%s/%s"), *OwnerKey, *PathPrefix), PathPrefix, Child, ArrayOrdinal);
		}
		return;
	}
	// Array: each element carries a bracketed segment. WHERE THE ELEMENT IS THE CHILD, that segment is the child's own
	// IDENTITY rather than its position - a positional key is minted from the live array length, so two people each
	// appending one child both mint the same next index, and because sibling rows are filed by CLASS those land in
	// different files where a text merge sees no overlap at all. Where the element merely CONTAINS a child (an array
	// of structs) the index stays: that segment is structural path, and a struct element has no identity to use.
	if (const FArrayProperty* Arr = CastField<FArrayProperty>(Prop))
	{
		const FObjectProperty* InnerObj = CastField<FObjectProperty>(Arr->Inner);
		const bool bElementIsChild = InnerObj && Arr->Inner->HasAnyPropertyFlags(CPF_InstancedReference);

		FScriptArrayHelper Helper(Arr, ValuePtr);
		for (int32 Idx = 0; Idx < Helper.Num(); ++Idx)
		{
			FString Segment = FString::Printf(TEXT("%s[%d]"), *PathPrefix, Idx);
			if (bElementIsChild)
			{
				// Rewards are the only instanced-child kind the corpus has. Naming the class here is honest about
				// that; a second kind turns this into a small dispatch rather than a rewrite.
				const UObject* Element = InnerObj->GetObjectPropertyValue(Helper.GetRawPtr(Idx));
				if (const UQuestRewardBase* Reward = Cast<UQuestRewardBase>(Element))
				{
					if (Reward->RewardGuid.IsValid())
					{
						Segment = FString::Printf(TEXT("%s[%s]"), *PathPrefix, *Reward->RewardGuid.ToString(EGuidFormats::Digits));
					}
				}
			}
			// The ordinal rides SEPARATELY: position is still meaning for a reward array (grant sequence), it just
			// stops being identity. INDEX_NONE where the element is not itself the child - it has no position of its own.
			ForEachQuestInstancedChild(Arr->Inner, Helper.GetRawPtr(Idx), OwnerKey, Segment, Visit,
			                           bElementIsChild ? Idx : INDEX_NONE);
		}
		return;
	}
	// Map: each VALUE carries a [KeyExport] segment (corpus case: questline rewards keyed by outcome tag).
	if (const FMapProperty* Map = CastField<FMapProperty>(Prop))
	{
		FScriptMapHelper Helper(Map, ValuePtr);
		for (FScriptMapHelper::FIterator It(Helper); It; ++It)
		{
			const FString KeyExport = ExportQuestChildMapKey(*Map->KeyProp, Helper.GetKeyPtr(It));
			ForEachQuestInstancedChild(Map->ValueProp, Helper.GetValuePtr(It), OwnerKey,
			                           FString::Printf(TEXT("%s[%s]"), *PathPrefix, *KeyExport), Visit);
		}
		return;
	}
}

FString QuestEdgeVerb(FName PinCategory, FName TargetCategory)
{
	const FString Verb = QuestEdgeVerbs::VerbForConnection(PinCategory, TargetCategory);
	// QuestEdgeVerbs::Parse also accepts the category spelling for extension pins.
	return Verb.IsEmpty() ? FString::Printf(TEXT("wire:%s"), *PinCategory.ToString()) : Verb;
}

static FString QuestEdgeType(const UEdGraphPin& Output, FName TargetCategory)
{
	return FString::Printf(TEXT("%s(%s)"), *QuestEdgeVerb(Output.PinType.PinCategory, TargetCategory), *Output.PinName.ToString());
}

void CollectQuestWireEdges(const UQuestlineNodeBase* Node, const FQuestlineGraphTraversalPolicy& Policy, TArray<FQuestDataEdge>& OutEdges)
{
	if (!Node) return;
	const FString FromKey = Node->QuestGuid.ToString(EGuidFormats::Digits);
	const auto* Entry = Cast<UQuestlineNode_Entry>(Node);
	for (const UEdGraphPin* Pin : Node->Pins)
	{
		if (!Pin || Pin->Direction != EGPD_Output || Pin->bOrphanedPin)
		{
			continue;
		}
		// Fresh Visited per source pin: the walker's visited set is node-granular, so sharing one across pins would
		// suppress legitimate edges from later pins.
		TArray<const UEdGraphPin*> Terminals;
		TSet<const UEdGraphNode*> Visited;
		Policy.CollectDownstreamTerminalInputs(Pin, Terminals, Visited);
		for (const UEdGraphPin* Terminal : Terminals)
		{
			if (!Terminal || Terminal->bOrphanedPin) continue;
			const UQuestlineNodeBase* ToNode = Cast<UQuestlineNodeBase>(Terminal->GetOwningNode());
			if (!ToNode)
			{
				continue;   // non-questline node downstream - shouldn't occur; skip defensively
			}
			const FString Type = QuestEdgeType(*Pin, Terminal->PinType.PinCategory);
			FQuestDataEdge& Edge = OutEdges.Add_GetRef({ FromKey, Type, ToNode->QuestGuid.ToString(EGuidFormats::Digits) });
			if (Entry && Entry->FindExposedSignal(*Pin)) Edge.EntrySignalGuid = Pin->PersistentGuid;
		}
	}
}

FString QuestWireIdentity(const FQuestDataEdge& Edge)
{
	const FString Source = Edge.EntrySignalGuid.IsValid()
		? FString::Printf(TEXT("%s@%s"), *Edge.EntrySignalGuid.ToString(EGuidFormats::Digits),
			*QuestEdgeVerbs::Parse(Edge.Type).TargetCategory().ToString())
		: Edge.Type;
	return FString::Printf(TEXT("%s|%s|%s"), *Edge.From, *Source, *Edge.To);
}

void CompareQuestEdges(const TArray<FQuestDataEdge>& Incoming, const TArray<FQuestDataEdge>& Live, const TMap<FString, FString>& GuidByKey,
					   const TMap<FString, const UQuestlineNodeBase*>& NodeByGuid, TArray<FQuestDataEdge>& OutAdded, TArray<FQuestDataEdge>& OutRemoved,
					   const TMap<FString, UQuestlineNodeBase*>* IncomingPinLayouts, TArray<FString>* OutRefusals)
{
	TMap<FString, FQuestDataEdge> LiveById;

	TMap<const UEdGraphPin*, TSet<FString>> ProjectedSources;
	auto Canonical = [&](const FQuestDataEdge& Edge, bool bIncoming)
	{
		const FString* From = GuidByKey.Find(Edge.From);
		const FString* To = GuidByKey.Find(Edge.To);
		FQuestDataEdge Result{From ? *From : Edge.From, Edge.Type, To ? *To : Edge.To, Edge.EntrySignalGuid};
		const auto Selector = QuestEdgeVerbs::Parse(Edge.Type);
		const UQuestlineNodeBase* Destination = bIncoming && IncomingPinLayouts ? IncomingPinLayouts->FindRef(Result.To) : nullptr;
		if (!Destination && (!bIncoming || !IncomingPinLayouts || !IncomingPinLayouts->Contains(Result.To)))
			Destination = NodeByGuid.FindRef(Result.To);

		// A stable Entry GUID only identifies the source. The destination must still be unambiguous.
		bool bAmbiguousInput = false;
		const UEdGraphPin* Input = Destination ? ResolveQuestInput(*Destination, Selector.SourceCategory, Edge.Type,
			EQuestInputUse::Preview, nullptr, &bAmbiguousInput) : nullptr;
		if (bIncoming && bAmbiguousInput && OutRefusals)
		{
			OutRefusals->AddUnique(FString::Printf(TEXT("Cannot connect '%s' from '%s' to '%s': multiple inputs match the destination role '%s'."),
				*Edge.Type, *Edge.From, *Edge.To, *Selector.TargetCategory().ToString()));
			return Result;
		}
		if (Result.EntrySignalGuid.IsValid()) return Result;

		// Text selectors name a pin in the incoming layout. Existing links already know the physical pin they use.
		const UQuestlineNodeBase* Node = bIncoming && IncomingPinLayouts ? IncomingPinLayouts->FindRef(Result.From) : nullptr;
		// Step outcomes can be previewed directly from ObjectiveClass. Container outcomes depend on their child graphs.
		if (!Node && bIncoming && IncomingPinLayouts && IncomingPinLayouts->Contains(Result.From)) return Result;
		if (!Node) Node = NodeByGuid.FindRef(Result.From);
		if (!Node) return Result;

		bool bAmbiguous = false;
		const auto* Entry = Cast<UQuestlineNode_Entry>(Node);
		if (const auto* Pin = ResolveQuestSourcePin(const_cast<UQuestlineNodeBase*>(Node), Edge.Type, &bAmbiguous))
		{
			if (Entry && Entry->FindExposedSignal(*Pin)) Result.EntrySignalGuid = Pin->PersistentGuid;
			FName TargetCategory = Selector.TargetCategory();
			// A combinator's inputs form a bank. The resolver assigns its next vacant slot on connect.
			if (bIncoming && Input && OutRefusals && !QuestTopology::IsConditionSlot(*Input))
			{
				auto& Sources = ProjectedSources.FindOrAdd(Input);
				Sources.Add(Result.From + TEXT(".") + Pin->PinName.ToString());
				if (QuestTopology::OverCapacity(*Input, Sources.Num()))
					OutRefusals->AddUnique(FString::Printf(TEXT("Multiple prerequisite sources on %s.%s"),
						*Edge.To, *Input->PinName.ToString()));
			}
			if (bIncoming && Selector.ExplicitTarget.IsNone())
			{
				if (Input) TargetCategory = Input->PinType.PinCategory;
				Result.Type = QuestEdgeType(*Pin, TargetCategory);
				if (LiveById.Contains(QuestWireIdentity(Result))) return Result;

				// A legacy selector must not retarget an existing connection whose input differs from its default.
				const auto* ExistingNode = NodeByGuid.FindRef(Result.To);
				if (!ExistingNode) return Result;
				for (const UEdGraphPin* Existing : ExistingNode->Pins)
				{
					if (!Existing || Existing->Direction != EGPD_Input) continue;
					const FName Alternative = Existing->PinType.PinCategory;
					if (Alternative == TargetCategory) continue;
					Result.Type = QuestEdgeType(*Pin, Alternative);
					if (!LiveById.Contains(QuestWireIdentity(Result))) continue;
					if (OutRefusals)
					{
						OutRefusals->Add(FString::Printf(TEXT("Legacy edge '%s' from '%s' to '%s' leaves the destination unspecified. "
							"The existing wire uses a different input. Re-export the graph or specify the destination in Source Data."),
							*Edge.Type, *Edge.From, *Edge.To));
					}
					return Result;
				}
			}
			if (bIncoming && OutRefusals && Destination && !Selector.ExplicitTarget.IsNone() && !Input)
			{
				OutRefusals->Add(FString::Printf(TEXT("Cannot connect '%s' from '%s' to '%s': input role '%s' is unavailable after Apply."),
					*Edge.Type, *Edge.From, *Edge.To, *TargetCategory.ToString()));
			}
			Result.Type = QuestEdgeType(*Pin, TargetCategory);
		}
		else if (bIncoming && OutRefusals && (bAmbiguous || Entry || Node->IsA<UQuestlineNode_Step>()))
		{
			OutRefusals->Add(FString::Printf(TEXT("Cannot identify the output '%s' on '%s' for edge to '%s'. Check the source's pin type and signal."),
				*Edge.Type, *Edge.From, *Edge.To));
		}
		return Result;
	};

	auto IsWiring = [](const FQuestDataEdge& Edge) { return !Edge.Type.StartsWith(TEXT("contains(")); };

	for (const FQuestDataEdge& Edge : Live)
	{
		if (IsWiring(Edge)) { const FQuestDataEdge C = Canonical(Edge, false); LiveById.Add(QuestWireIdentity(C), C); }
	}
	TMap<FString, FQuestDataEdge> IncomingById;
	for (const FQuestDataEdge& Edge : Incoming)
	{
		if (IsWiring(Edge)) { const FQuestDataEdge C = Canonical(Edge, true); IncomingById.Add(QuestWireIdentity(C), C); }
	}

	// Logical identity ignores the ordinal of interchangeable inputs. A wire that survives
	// logically may still need to move when its physical input disappears. Plan both sides
	// before reconstruction so the editor never has to preserve a linked orphan.
	for (const auto& [Id, Edge] : IncomingById)
	{
		const FQuestDataEdge* Existing = LiveById.Find(Id);
		if (!Existing)
		{
			OutAdded.Add(Edge);
			continue;
		}
		const auto* Layout = IncomingPinLayouts ? IncomingPinLayouts->FindRef(Edge.To) : nullptr;
		const auto* Destination = NodeByGuid.FindRef(Edge.To);
		auto* Source = const_cast<UQuestlineNodeBase*>(NodeByGuid.FindRef(Edge.From));
		if (!Layout || !Destination || !Source) continue;
		const auto* Output = ResolveQuestSourcePin(Source, Existing->Type);
		const auto* Input = Output ? ResolveQuestInput(*Destination, Output->PinType.PinCategory,
			Existing->Type, EQuestInputUse::Disconnect, Output) : nullptr;
		if (!Input || Layout->FindPin(Input->PinName, EGPD_Input)) continue;
		if (!ResolveQuestInput(*Layout, Output->PinType.PinCategory, Edge.Type, EQuestInputUse::Preview)) continue;
		OutRemoved.Add(*Existing);
		OutAdded.Add(Edge);
	}
	for (const auto& [Id, Edge] : LiveById) if (!IncomingById.Contains(Id)) OutRemoved.Add(Edge);

	auto ByIdentity = [](const FQuestDataEdge& A, const FQuestDataEdge& B)
	{
		return FString::Printf(TEXT("%s|%s|%s"), *A.From, *A.Type, *A.To) < FString::Printf(TEXT("%s|%s|%s"), *B.From, *B.Type, *B.To);
	};
	OutAdded.Sort(ByIdentity);     // deterministic reporting; map iteration order is not
	OutRemoved.Sort(ByIdentity);
}


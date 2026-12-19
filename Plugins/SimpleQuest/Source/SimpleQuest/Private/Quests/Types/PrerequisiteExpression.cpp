// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/Types/PrerequisiteExpression.h"

#include "GameplayTagsManager.h"
#include "SimpleQuestLog.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Utilities/QuestTagComposer.h"


FPrereqLeafFieldContract GetPrereqFieldContract(EPrerequisiteExpressionType Type)
{
	using R = EPrereqLeafFieldRole;
	FPrereqLeafFieldContract C;
	switch (Type)
	{
	case EPrerequisiteExpressionType::Always:
		break;                                                            // no fields
	case EPrerequisiteExpressionType::Leaf:
		C.LeafTag = R::FactChannel;                                       // live WorldState fact
		break;
	case EPrerequisiteExpressionType::Leaf_Resolution:                   // legacy (no live authoring path)
		C.LeafTag = R::BridgeDisplayOnly;
		C.LeafQuestTag = R::QuestScope;
		C.LeafOutcomeTag = R::OutcomeMatch;
		break;
	case EPrerequisiteExpressionType::Leaf_Entry:
		C.LeafQuestTag = R::QuestScope;
		C.LeafOutcomeTag = R::OutcomeMatch;                              // LeafTag NOT populated for Entry
		break;
	case EPrerequisiteExpressionType::Leaf_Path:
		C.LeafTag = R::MirrorFact;                                        // read ONLY when ResettableRead selects it
		C.LeafQuestTag = R::QuestScope;
		C.LeafPathIdentity = R::PathMatch;
		C.ResettableRead = R::ResettableSelect;
		break;
	case EPrerequisiteExpressionType::Leaf_Outcome:
		C.LeafOutcomeTag = R::OutcomeMatchAndChannel;                    // context-free: no QuestScope
		break;
	case EPrerequisiteExpressionType::And:
	case EPrerequisiteExpressionType::Or:
	case EPrerequisiteExpressionType::Not:
		C.ChildIndices = R::Children;
		break;
	}
	return C;
}

#if !UE_BUILD_SHIPPING
// bSourceTagsResolvable == false means the caller derived this node's tag fields from legitimate, non-None source
// NAMES that simply are not registered in the GameplayTag registry yet - the expected state on the FIRST compile of a
// never-before-registered asset (the identity + state tags don't exist until that pass creates them; a second pass
// then sees them valid). In that window an invalid tag is NOT builder drift, so the registry-dependent checks are
// downgraded to a Verbose log: a genuinely-missing field still surfaces, but the benign first-pass transient stays
// quiet. The registry-INDEPENDENT checks (LeafPathIdentity is a plain FName the builder either set or didn't) always
// ensure - those catch real drift regardless of registration timing. Callers with pre-resolved tags pass true.
static void ValidatePrereqNodeAgainstContract(const FPrerequisiteExpressionNode& Node, bool bSourceTagsResolvable = true)
{
	const FPrereqLeafFieldContract C = GetPrereqFieldContract(Node.Type);
	auto RequiresTag = [](EPrereqLeafFieldRole Role) { return Role != EPrereqLeafFieldRole::Unused
		&& Role != EPrereqLeafFieldRole::BridgeDisplayOnly && Role != EPrereqLeafFieldRole::MirrorFact; };

	// Registry-INDEPENDENT: LeafPathIdentity is a plain FName the builder sets directly - its absence is always drift.
	ensureMsgf(C.LeafPathIdentity == EPrereqLeafFieldRole::Unused || !Node.LeafPathIdentity.IsNone(),
		TEXT("Prereq node Type=%d requires LeafPathIdentity but it is None"), (int32)Node.Type);

	// Registry-DEPENDENT: a contract-required tag field must be valid ONCE its source name is registered. Before that
	// (first-compile transient) an invalid tag is expected, not drift - log Verbose instead of ensuring.
	auto CheckTag = [&](bool bRequired, bool bValid, const TCHAR* Field)
	{
		if (!bRequired || bValid) return;
		if (bSourceTagsResolvable)
			ensureMsgf(false, TEXT("Prereq node Type=%d requires %s but it is invalid"), (int32)Node.Type, Field);
		else
			UE_LOG(LogSimpleQuest, Verbose,
				TEXT("Prereq node Type=%d: %s unresolved (source tag not yet registered - expected on first compile)"),
				(int32)Node.Type, Field);
	};
	CheckTag(RequiresTag(C.LeafQuestTag),   Node.LeafQuestTag.IsValid(),   TEXT("LeafQuestTag"));
	CheckTag(RequiresTag(C.LeafOutcomeTag) && Node.LeafEntrySource.IsNone(), Node.LeafOutcomeTag.IsValid(), TEXT("LeafOutcomeTag"));
	CheckTag(C.LeafTag == EPrereqLeafFieldRole::FactChannel, Node.LeafTag.IsValid(), TEXT("LeafTag (fact channel)"));
}
#endif

static bool IsEntrySatisfied(const FPrerequisiteExpressionNode& Node, const UQuestStateSubsystem* StateSubsystem)
{
	if (!StateSubsystem || !Node.LeafQuestTag.IsValid()) return false;
	return Node.LeafEntrySource.IsNone()
		? StateSubsystem->HasEnteredWith(Node.LeafQuestTag, Node.LeafOutcomeTag)
		: StateSubsystem->HasEnteredFrom(Node.LeafQuestTag, Node.LeafEntrySource, Node.LeafOutcomeTag);
}

bool FPrerequisiteExpression::Evaluate(const UWorldStateSubsystem* WorldState, const UQuestStateSubsystem* StateSubsystem) const
{
	if (Nodes.IsEmpty()) return true;
	return EvaluateNode(RootIndex, WorldState, StateSubsystem);
}

FQuestPrereqStatus FPrerequisiteExpression::EvaluateWithLeafStatus(const UWorldStateSubsystem* WorldState,
	const UQuestStateSubsystem* StateSubsystem) const
{
	FQuestPrereqStatus Status;

	if (Nodes.IsEmpty())
	{
		Status.bIsAlways = true;
		Status.bSatisfied = true;
		return Status;
	}

	Status.bIsAlways = false;

	// Walk per-node and emit one FQuestPrereqLeafStatus per leaf-typed node, branching on leaf kind. Replaces the
	// previous CollectLeafTags + per-tag iteration since mixed leaf types make the flat-tag-array shape lossy:
	// Leaf_Resolution leaves require the (QuestTag, OutcomeTag) pair, not just a single tag, to evaluate. LeafTag
	// is still emitted onto the status entry for display compatibility (matches the bridge tag stamped by the
	// compiler) so blocker-list rendering stays untouched through this batch.
	for (const FPrerequisiteExpressionNode& Node : Nodes)
	{
		if (Node.Type == EPrerequisiteExpressionType::Leaf)
		{
			FQuestPrereqLeafStatus LeafStatus;
			LeafStatus.LeafTag = FQuestTagComposer::ResolveStateFactRedirect(Node.LeafTag);
			LeafStatus.bSatisfied = WorldState && LeafStatus.LeafTag.IsValid() && WorldState->HasFact(LeafStatus.LeafTag);
			Status.Leaves.Add(LeafStatus);
		}
		else if (Node.Type == EPrerequisiteExpressionType::Leaf_Resolution)
		{
			FQuestPrereqLeafStatus LeafStatus;
			LeafStatus.SourceQuestTag = Node.LeafQuestTag;
			LeafStatus.LeafTag = Node.LeafTag;  // bridge fact tag: preserves blocker-display API shape
			LeafStatus.bSatisfied = StateSubsystem
				&& Node.LeafQuestTag.IsValid()
				&& Node.LeafOutcomeTag.IsValid()
				&& StateSubsystem->HasResolvedWith(Node.LeafQuestTag, Node.LeafOutcomeTag);
			Status.Leaves.Add(LeafStatus);
		}
		else if (Node.Type == EPrerequisiteExpressionType::Leaf_Entry)
		{
			FQuestPrereqLeafStatus LeafStatus;
			// Entry leaves have no bridge LeafTag (no WorldState entry fact post-2c). Synthesize a designer-
			// readable identifier from the (QuestTag, OutcomeTag) pair so blocker-display UI can render
			// "Quest <X> entered with outcome <Y>" without a separate display path.
			LeafStatus.LeafTag = Node.LeafQuestTag;  // best available identifier; OutcomeTag captured below
			LeafStatus.SourceQuestTag = Node.LeafQuestTag;
			LeafStatus.bSatisfied = IsEntrySatisfied(Node, StateSubsystem);
			Status.Leaves.Add(LeafStatus);
		}
		else if (Node.Type == EPrerequisiteExpressionType::Leaf_Path)
		{
			FQuestPrereqLeafStatus LeafStatus;
			LeafStatus.LeafTag = FQuestTagComposer::ResolveStateFactRedirect(Node.LeafTag);
			LeafStatus.SourceQuestTag    = Node.LeafQuestTag;
			LeafStatus.SourcePathIdentity = Node.LeafPathIdentity;
			// Match EvaluateNode: resettable path leaves report against the per-run mirror fact, permanent ones
			// against the resolution registry, so display tracks the re-gated state after a reset.
			LeafStatus.bSatisfied = Node.bResettableRead
				? (WorldState && LeafStatus.LeafTag.IsValid() && WorldState->HasFact(LeafStatus.LeafTag))
				: (StateSubsystem && Node.LeafQuestTag.IsValid() && !Node.LeafPathIdentity.IsNone()
					&& StateSubsystem->HasResolvedAtPath(Node.LeafQuestTag, Node.LeafPathIdentity));
			Status.Leaves.Add(LeafStatus);
		}
		else if (Node.Type == EPrerequisiteExpressionType::Leaf_Outcome)
		{
			FQuestPrereqLeafStatus LeafStatus;
			LeafStatus.LeafTag = Node.LeafOutcomeTag;  // bridge: outcome tag IS the identifier for context-free leaves
			LeafStatus.bSatisfied = StateSubsystem
				&& Node.LeafOutcomeTag.IsValid()
				&& StateSubsystem->HasAnyQuestResolvedWith(Node.LeafOutcomeTag);
			Status.Leaves.Add(LeafStatus);
		}
	}	

	Status.bSatisfied = EvaluateNode(RootIndex, WorldState, StateSubsystem);

	return Status;
}

bool FPrerequisiteExpression::EvaluateNode(int32 NodeIndex, const UWorldStateSubsystem* WorldState,
	const UQuestStateSubsystem* StateSubsystem) const
{
	if (!Nodes.IsValidIndex(NodeIndex)) return true;
	const FPrerequisiteExpressionNode& Node = Nodes[NodeIndex];

	switch (Node.Type)
	{
	case EPrerequisiteExpressionType::Always:
		return true;

	case EPrerequisiteExpressionType::Leaf:
		{
			const bool bHas = WorldState && WorldState->HasFact(FQuestTagComposer::ResolveStateFactRedirect(Node.LeafTag));
			UE_LOG(LogSimpleQuestActivation, VeryVerbose, TEXT("Prereq leaf [Fact]: '%s' (valid=%d) → HasFact=%d"),
				*Node.LeafTag.ToString(), Node.LeafTag.IsValid(), bHas);
			return bHas;
		}

	case EPrerequisiteExpressionType::Leaf_Resolution:
		{
			const bool bResolved = StateSubsystem
				&& Node.LeafQuestTag.IsValid()
				&& Node.LeafOutcomeTag.IsValid()
				&& StateSubsystem->HasResolvedWith(Node.LeafQuestTag, Node.LeafOutcomeTag);
			UE_LOG(LogSimpleQuestActivation, VeryVerbose, TEXT("Prereq leaf [Resolution]: quest='%s' outcome='%s' → HasResolvedWith=%d"),
				*Node.LeafQuestTag.ToString(), *Node.LeafOutcomeTag.ToString(), bResolved);
			return bResolved;
		}

	case EPrerequisiteExpressionType::Leaf_Entry:
		{
			const bool bEntered = IsEntrySatisfied(Node, StateSubsystem);
			UE_LOG(LogSimpleQuestActivation, VeryVerbose, TEXT("Prereq Entry: quest='%s' source='%s' outcome='%s' satisfied=%d"),
				*Node.LeafQuestTag.ToString(), *Node.LeafEntrySource.ToString(), *Node.LeafOutcomeTag.ToString(), bEntered);
			return bEntered;
		}

	case EPrerequisiteExpressionType::Leaf_Path:
		{
			// Resettable path leaves read the per-run mirror fact (cleared on replay reset); permanent ones read
			// the append-only resolution registry. The two agree until a reset clears the mirror - that gap is
			// exactly what re-gates a replayed chapter.
			const bool bSatisfied = Node.bResettableRead
				? (WorldState && Node.LeafTag.IsValid() && WorldState->HasFact(FQuestTagComposer::ResolveStateFactRedirect(Node.LeafTag)))
				: (StateSubsystem && Node.LeafQuestTag.IsValid() && !Node.LeafPathIdentity.IsNone()
					&& StateSubsystem->HasResolvedAtPath(Node.LeafQuestTag, Node.LeafPathIdentity));
			UE_LOG(LogSimpleQuestActivation, VeryVerbose, TEXT("Prereq leaf [Path]: quest='%s' path='%s' read=%s → %d"),
				*Node.LeafQuestTag.ToString(), *Node.LeafPathIdentity.ToString(),
				Node.bResettableRead ? TEXT("mirror") : TEXT("registry"), bSatisfied);
			return bSatisfied;
		}
		
	case EPrerequisiteExpressionType::Leaf_Outcome:
		{
			const bool bResolved = StateSubsystem
				&& Node.LeafOutcomeTag.IsValid()
				&& StateSubsystem->HasAnyQuestResolvedWith(Node.LeafOutcomeTag);
			UE_LOG(LogSimpleQuestActivation, VeryVerbose, TEXT("Prereq leaf [Outcome]: outcome='%s' → HasAnyQuestResolvedWith=%d"),
				*Node.LeafOutcomeTag.ToString(), bResolved);
			return bResolved;
		}

	case EPrerequisiteExpressionType::And:
		for (int32 ChildIdx : Node.ChildIndices)
		{
			if (!EvaluateNode(ChildIdx, WorldState, StateSubsystem)) return false;
		}
		return true;

	case EPrerequisiteExpressionType::Or:
		for (int32 ChildIdx : Node.ChildIndices)
		{
			if (EvaluateNode(ChildIdx, WorldState, StateSubsystem)) return true;
		}
		return false;

	case EPrerequisiteExpressionType::Not:
		return Node.ChildIndices.Num() > 0 && !EvaluateNode(Node.ChildIndices[0], WorldState, StateSubsystem);
	}
	return true;
}

EPrereqTriState FPrerequisiteExpression::EvaluateWithHolds(const UWorldStateSubsystem* WorldState, const UQuestStateSubsystem* StateSubsystem, const TFunctionRef<bool(FGameplayTag)>& IsSourceHeld) const
{
	return EvaluateNodeWithHolds(RootIndex, WorldState, StateSubsystem, IsSourceHeld);
}

EPrereqTriState FPrerequisiteExpression::EvaluateNodeWithHolds(int32 NodeIndex, const UWorldStateSubsystem* WorldState, const UQuestStateSubsystem* StateSubsystem, const TFunctionRef<bool(FGameplayTag)>& IsSourceHeld) const
{
	if (!Nodes.IsValidIndex(NodeIndex)) return EPrereqTriState::Satisfied;
	const FPrerequisiteExpressionNode& Node = Nodes[NodeIndex];

	switch (Node.Type)
	{
	case EPrerequisiteExpressionType::And:
		{
			// Unsatisfied dominates: one unsatisfied child settles it regardless of what the others are doing. Only
			// when nothing is unsatisfied does an unreadable child matter.
			bool bAnyIndeterminate = false;
			for (const int32 ChildIdx : Node.ChildIndices)
			{
				switch (EvaluateNodeWithHolds(ChildIdx, WorldState, StateSubsystem, IsSourceHeld))
				{
				case EPrereqTriState::Unsatisfied:   return EPrereqTriState::Unsatisfied;
				case EPrereqTriState::Indeterminate: bAnyIndeterminate = true; break;
				default: break;
				}
			}
			return bAnyIndeterminate ? EPrereqTriState::Indeterminate : EPrereqTriState::Satisfied;
		}

	case EPrerequisiteExpressionType::Or:
		{
			// Satisfied dominates, and this is the whole reason for three values: a satisfied branch releases the node
			// even while another branch is held, because that branch needed nothing from the held quest.
			bool bAnyIndeterminate = false;
			for (const int32 ChildIdx : Node.ChildIndices)
			{
				switch (EvaluateNodeWithHolds(ChildIdx, WorldState, StateSubsystem, IsSourceHeld))
				{
				case EPrereqTriState::Satisfied:     return EPrereqTriState::Satisfied;
				case EPrereqTriState::Indeterminate: bAnyIndeterminate = true; break;
				default: break;
				}
			}
			return bAnyIndeterminate ? EPrereqTriState::Indeterminate : EPrereqTriState::Unsatisfied;
		}

	case EPrerequisiteExpressionType::Not:
		{
			if (Node.ChildIndices.Num() == 0) return EPrereqTriState::Unsatisfied;
			switch (EvaluateNodeWithHolds(Node.ChildIndices[0], WorldState, StateSubsystem, IsSourceHeld))
			{
			case EPrereqTriState::Satisfied:   return EPrereqTriState::Unsatisfied;
			case EPrereqTriState::Unsatisfied: return EPrereqTriState::Satisfied;
			default:                           return EPrereqTriState::Indeterminate;
			}
		}

	default:
		{
			// Every leaf kind, plus Always. The leaf's SOURCE decides readability; its TRUTH is still decided by
			// EvaluateNode, so there is exactly one definition of what each leaf kind means and the two cannot drift.
			// LeafQuestTag is empty for Always and for Leaf_Outcome, and both are simply never holdable.
			if (Node.LeafQuestTag.IsValid() && IsSourceHeld(Node.LeafQuestTag))
			{
				UE_LOG(LogSimpleQuestActivation, VeryVerbose,
					TEXT("Prereq leaf source '%s' is HELD - evaluating as Indeterminate"), *Node.LeafQuestTag.ToString());
				return EPrereqTriState::Indeterminate;
			}
			return EvaluateNode(NodeIndex, WorldState, StateSubsystem)
				? EPrereqTriState::Satisfied : EPrereqTriState::Unsatisfied;
		}
	}
}

void FPrerequisiteExpression::CollectLeafTags(TArray<FGameplayTag>& OutTags) const
{
	if (Nodes.IsEmpty()) return;
	CollectLeafTagsFromNode(RootIndex, OutTags);
}

void FPrerequisiteExpression::CollectLeafTagsFromNode(int32 NodeIndex, TArray<FGameplayTag>& OutTags) const
{
	if (!Nodes.IsValidIndex(NodeIndex)) return;
	const FPrerequisiteExpressionNode& Node = Nodes[NodeIndex];

	// Leaf kinds that emit a bridge LeafTag get counted here. Subscription wiring on the call sites continues
	// to subscribe via the type-appropriate channel - this helper is used by leaf-count logging, not by the
	// subscription path (which uses CollectLeaves with the typed descriptor).
	if (Node.Type == EPrerequisiteExpressionType::Leaf
	 || Node.Type == EPrerequisiteExpressionType::Leaf_Resolution
	 || Node.Type == EPrerequisiteExpressionType::Leaf_Path)
	{
		OutTags.AddUnique(Node.LeafTag);
		return;
	}
	if (Node.Type == EPrerequisiteExpressionType::Leaf_Outcome)
	{
		// Outcome leaves have no node-context bridge - the outcome tag itself is the identifier. LeafTag is
		// populated by AddOutcomeLeaf directly to the outcome tag for examiner display compatibility.
		OutTags.AddUnique(Node.LeafOutcomeTag);
		return;
	}
	for (int32 ChildIdx : Node.ChildIndices)
	{
		CollectLeafTagsFromNode(ChildIdx, OutTags);
	}
}

void FPrerequisiteExpression::CollectLeaves(TArray<FPrereqLeafDescriptor>& OutLeaves) const
{
	if (Nodes.IsEmpty()) return;
	CollectLeavesFromNode(RootIndex, OutLeaves);
}

void FPrerequisiteExpression::CollectLeavesFromNode(int32 NodeIndex, TArray<FPrereqLeafDescriptor>& OutLeaves) const
{
	if (!Nodes.IsValidIndex(NodeIndex)) return;
	const FPrerequisiteExpressionNode& Node = Nodes[NodeIndex];

	if (Node.Type == EPrerequisiteExpressionType::Leaf)
	{
		FPrereqLeafDescriptor Desc;
		Desc.Type = EPrerequisiteExpressionType::Leaf;
		Desc.FactTag = FQuestTagComposer::ResolveStateFactRedirect(Node.LeafTag);
		OutLeaves.Add(Desc);
		return;
	}
	if (Node.Type == EPrerequisiteExpressionType::Leaf_Resolution)
	{
		FPrereqLeafDescriptor Desc;
		Desc.Type = EPrerequisiteExpressionType::Leaf_Resolution;
		Desc.LeafQuestTag = Node.LeafQuestTag;
		Desc.LeafOutcomeTag = Node.LeafOutcomeTag;
		OutLeaves.Add(Desc);
		return;
	}
	if (Node.Type == EPrerequisiteExpressionType::Leaf_Entry)
	{
		FPrereqLeafDescriptor Desc;
		Desc.Type = EPrerequisiteExpressionType::Leaf_Entry;
		Desc.LeafQuestTag = Node.LeafQuestTag;
		Desc.LeafOutcomeTag = Node.LeafOutcomeTag;
		OutLeaves.Add(Desc);
		return;
	}
	if (Node.Type == EPrerequisiteExpressionType::Leaf_Path)
	{
		FPrereqLeafDescriptor Desc;
		Desc.Type = EPrerequisiteExpressionType::Leaf_Path;
		Desc.LeafQuestTag = Node.LeafQuestTag;
		Desc.LeafPathIdentity = Node.LeafPathIdentity;
		Desc.bResettableRead = Node.bResettableRead;
		if (Node.bResettableRead)
		{
			Desc.FactTag = FQuestTagComposer::ResolveStateFactRedirect(Node.LeafTag.IsValid() ? Node.LeafTag
				: FQuestTagComposer::ResolvePathFactTag(Node.LeafQuestTag, Node.LeafPathIdentity));
		}
		OutLeaves.Add(Desc);
		return;
	}
	if (Node.Type == EPrerequisiteExpressionType::Leaf_Outcome)
	{
		FPrereqLeafDescriptor Desc;
		Desc.Type = EPrerequisiteExpressionType::Leaf_Outcome;
		Desc.LeafOutcomeTag = Node.LeafOutcomeTag;
		OutLeaves.Add(Desc);
		return;
	}
	for (int32 ChildIdx : Node.ChildIndices)
	{
		CollectLeavesFromNode(ChildIdx, OutLeaves);
	}
}

void FPrerequisiteExpression::DebugDumpTo(TArray<FString>& OutLines, int32 NodeIndex, int32 Depth) const
{
	if (NodeIndex < 0) NodeIndex = RootIndex;
	if (!Nodes.IsValidIndex(NodeIndex))
	{
		OutLines.Add(FString::Printf(TEXT("%s<invalid idx %d>"), *FString::ChrN(Depth * 2, ' '), NodeIndex));
		return;
	}
	const FPrerequisiteExpressionNode& Node = Nodes[NodeIndex];
	const FString Indent = FString::ChrN(Depth * 2, ' ');
	switch (Node.Type)
	{
	case EPrerequisiteExpressionType::Always: OutLines.Add(Indent + TEXT("Always")); break;
	case EPrerequisiteExpressionType::Leaf:   OutLines.Add(FString::Printf(TEXT("%sLeaf [Fact] '%s' (valid=%d)"), *Indent, *Node.LeafTag.ToString(), Node.LeafTag.IsValid())); break;
	case EPrerequisiteExpressionType::Leaf_Resolution:
		{
			OutLines.Add(FString::Printf(TEXT("%sLeaf [Resolution] quest='%s' outcome='%s'"),
				*Indent,
				*Node.LeafQuestTag.ToString(),
				*Node.LeafOutcomeTag.ToString()));
			break;
		}
	case EPrerequisiteExpressionType::Leaf_Entry:
		{
			OutLines.Add(FString::Printf(TEXT("%sLeaf [Entry] quest='%s' outcome='%s'"),
				*Indent,
				*Node.LeafQuestTag.ToString(),
				*Node.LeafOutcomeTag.ToString()));
			break;
		}
	case EPrerequisiteExpressionType::Leaf_Path:
		{
			OutLines.Add(FString::Printf(TEXT("%sLeaf [Path] quest='%s' path='%s'"),
				*Indent,
				*Node.LeafQuestTag.ToString(),
				*Node.LeafPathIdentity.ToString()));
			break;
		}
	case EPrerequisiteExpressionType::Leaf_Outcome:
		{
			OutLines.Add(FString::Printf(TEXT("%sLeaf [Outcome] outcome='%s'"),
				*Indent,
				*Node.LeafOutcomeTag.ToString()));
			break;
		}
	case EPrerequisiteExpressionType::And:    OutLines.Add(Indent + FString::Printf(TEXT("AND (%d children)"), Node.ChildIndices.Num())); break;
	case EPrerequisiteExpressionType::Or:     OutLines.Add(Indent + FString::Printf(TEXT("OR (%d children)"), Node.ChildIndices.Num())); break;
	case EPrerequisiteExpressionType::Not:    OutLines.Add(Indent + TEXT("NOT")); break;
	}
}

int32 FPrerequisiteExpression::AddAlways()
{
	FPrerequisiteExpressionNode Node;
	Node.Type = EPrerequisiteExpressionType::Always;
	return Nodes.Add(Node);
}

int32 FPrerequisiteExpression::AddFactLeaf(const FGameplayTag& FactTag)
{
	FPrerequisiteExpressionNode Node;
	Node.Type = EPrerequisiteExpressionType::Leaf;
	Node.LeafTag = FactTag;
#if !UE_BUILD_SHIPPING
	// The caller resolves FactTag from a composed state-fact name via RequestGameplayTag(..., ErrorIfNotFound=false);
	// an invalid result here is the first-compile-before-registration transient, not drift. Signal that so the
	// validator downgrades the FactChannel check to Verbose rather than ensuring.
	ValidatePrereqNodeAgainstContract(Node, /*bSourceTagsResolvable=*/FactTag.IsValid());
#endif
	return Nodes.Add(Node);
}

int32 FPrerequisiteExpression::AddResolutionLeaf(FName NodeTagName, const FGameplayTag& OutcomeTag)
{
	// Bridge LeafTag preserved for Prereq Examiner display compat.
	FPrerequisiteExpressionNode Node;
	Node.Type = EPrerequisiteExpressionType::Leaf_Resolution;
	Node.LeafTag = UGameplayTagsManager::Get().RequestGameplayTag(
		FQuestTagComposer::MakeNodePathFact(NodeTagName, OutcomeTag.GetTagName()), false);
	Node.LeafQuestTag = UGameplayTagsManager::Get().RequestGameplayTag(NodeTagName, false);
	Node.LeafOutcomeTag = OutcomeTag;
#if !UE_BUILD_SHIPPING
	// Same rule AddPathLeaf applies: LeafQuestTag comes from RequestGameplayTag(..., ErrorIfNotFound=false), so an invalid
	// one means the name isn't registered yet (first-compile transient), not builder drift. Signal that rather than ensure.
	ValidatePrereqNodeAgainstContract(Node, Node.LeafQuestTag.IsValid());
#endif
	return Nodes.Add(Node);
}

int32 FPrerequisiteExpression::AddPathLeaf(FName NodeTagName, FName PathIdentity, bool bResettable)
{
	// Bridge LeafTag preserved for Prereq Examiner display compat - same MakeNodePathFact mechanism as
	// AddResolutionLeaf, keyed on the path identity directly rather than the outcome tag's name. Runtime
	// evaluation reads LeafQuestTag / LeafPathIdentity via UQuestStateSubsystem::HasResolvedAtPath; the bridge
	// tag is editor-side only UNLESS bResettable is set, in which case the same LeafTag doubles as the per-run
	// mirror fact the runtime reads (the resettable-replay projection). Path leaves are satisfied only when the
	// named quest resolved through this specific authored path - distinct from Leaf_Resolution which is
	// outcome-keyed and satisfies on any path producing the named outcome.
	FPrerequisiteExpressionNode Node;
	Node.Type = EPrerequisiteExpressionType::Leaf_Path;
	Node.LeafTag = UGameplayTagsManager::Get().RequestGameplayTag(FQuestTagComposer::MakeNodePathFact(NodeTagName, PathIdentity), false);
	Node.LeafQuestTag = UGameplayTagsManager::Get().RequestGameplayTag(NodeTagName, false);
	Node.LeafPathIdentity = PathIdentity;
	Node.bResettableRead = bResettable;
#if !UE_BUILD_SHIPPING
	// LeafQuestTag is derived from NodeTagName via RequestGameplayTag(..., ErrorIfNotFound=false). NodeTagName is
	// always a legitimate compiled name; an invalid LeafQuestTag means it isn't registered yet (first-compile
	// transient), not that the builder failed. Signal that; LeafPathIdentity (set directly above) is still hard-ensured.
	ValidatePrereqNodeAgainstContract(Node, /*bSourceTagsResolvable=*/Node.LeafQuestTag.IsValid());
#endif
	return Nodes.Add(Node);
}

int32 FPrerequisiteExpression::AddEntryLeaf(FName NodeTagName, const FGameplayTag& OutcomeTag)
{
	return AddEntryLeafFromSource(NodeTagName, OutcomeTag, NAME_None);
}

int32 FPrerequisiteExpression::AddEntryLeafFromSource(FName NodeTagName, const FGameplayTag& OutcomeTag, FName EntrySource)
{
	FPrerequisiteExpressionNode Node;
	Node.Type = EPrerequisiteExpressionType::Leaf_Entry;
	Node.LeafQuestTag = UGameplayTagsManager::Get().RequestGameplayTag(NodeTagName, false);
	Node.LeafOutcomeTag = OutcomeTag;
	Node.LeafEntrySource = EntrySource;
#if !UE_BUILD_SHIPPING
	// Same rule AddPathLeaf applies: LeafQuestTag comes from RequestGameplayTag(..., ErrorIfNotFound=false), so an invalid
	// one means the name isn't registered yet (first-compile transient), not builder drift. Signal that rather than ensure.
	ValidatePrereqNodeAgainstContract(Node, Node.LeafQuestTag.IsValid());
#endif
	return Nodes.Add(Node);
}

int32 FPrerequisiteExpression::AddOutcomeLeaf(const FGameplayTag& OutcomeTag)
{
	// Context-free outcome leaf - no quest-tag scoping. LeafOutcomeTag is BOTH the match criterion (passed to
	// HasAnyQuestResolvedWith at evaluation time) AND the subscribe channel (Phase 6a's outcome-channel publish
	// target). LeafTag mirrors the outcome tag so CollectLeafTags + examiner display can render the leaf identity
	// without a synthesized bridge fact (the outcome tag IS the identifier here, no node context to encode).
	FPrerequisiteExpressionNode Node;
	Node.Type = EPrerequisiteExpressionType::Leaf_Outcome;
	Node.LeafTag = OutcomeTag;
	Node.LeafOutcomeTag = OutcomeTag;
#if !UE_BUILD_SHIPPING
	ValidatePrereqNodeAgainstContract(Node);
#endif
	return Nodes.Add(Node);
}

int32 FPrerequisiteExpression::AddCombinator(EPrerequisiteExpressionType Type)
{
	checkf(Type == EPrerequisiteExpressionType::And || Type == EPrerequisiteExpressionType::Or,
		TEXT("AddCombinator only accepts And or Or; got %d"), static_cast<int32>(Type));
	FPrerequisiteExpressionNode Node;
	Node.Type = Type;
	return Nodes.Add(Node);
}

int32 FPrerequisiteExpression::AddNot()
{
	FPrerequisiteExpressionNode Node;
	Node.Type = EPrerequisiteExpressionType::Not;
	return Nodes.Add(Node);
}

void FPrerequisiteExpression::AddCombinatorChild(int32 ParentIndex, int32 ChildIndex)
{
	if (Nodes.IsValidIndex(ParentIndex) && ChildIndex != INDEX_NONE)
	{
		Nodes[ParentIndex].ChildIndices.Add(ChildIndex);
	}
}

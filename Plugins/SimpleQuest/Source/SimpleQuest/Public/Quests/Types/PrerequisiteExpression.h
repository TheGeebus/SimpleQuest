// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "PrerequisiteExpression.generated.h"

class UWorldStateSubsystem;
class UQuestStateSubsystem;

UENUM()
enum class EPrerequisiteExpressionType : uint8
{
	Always,				// no prereqs wired - trivially satisfied
	Leaf,				// single WorldState fact (queries UWorldStateSubsystem::HasFact on LeafTag)
	And,				// all children must be satisfied
	Or,					// any child must be satisfied
	Not,				// child must NOT be satisfied
	Leaf_Resolution,	// Legacy outcome-keyed quest-resolution check (queries UQuestStateSubsystem::HasResolvedWith
						// on LeafQuestTag and LeafOutcomeTag). Superseded by Leaf_Path (for pin-wired authoring) and
						// Leaf_Outcome (for context-free outcome authoring); no current authoring path emits it.
						// Retained for back-compat deserialization of assets compiled before the Path/Outcome split.
						// Appended at the end so existing assets stamped with int values 0–4 continue to deserialize.
	Leaf_Entry,			// Start pin check: whether LeafSource has led into LeafQuestTag with LeafOutcomeTag
						// (queries UQuestStateSubsystem::HasEnteredFrom). Appended at the end so existing
						// serialized assets continue to deserialize correctly.
	Leaf_Path,			// Path-keyed quest-resolution check (queries UQuestStateSubsystem::HasResolvedAtPath on
						// LeafQuestTag and LeafPathIdentity). Satisfies only when the named quest resolved
						// through the specific authored path. This is what pin-wire prereq authoring emits -
						// the designer wired a specific output pin into a Prereq input, so only that pin's
						// resolution satisfies. Distinct from Leaf_Resolution: a quest with two paths sharing
						// an outcome tag will satisfy Leaf_Resolution on either path's resolution, but
						// Leaf_Path only on the named path's. Appended at the end so existing assets stamped
						// with int values 0–6 continue to deserialize correctly.
	Leaf_Outcome		// Context-free outcome leaf - satisfies when ANY quest has resolved with LeafOutcomeTag
						// (or any descendant via gameplay-tag hierarchy). Queries UQuestStateSubsystem::
						// HasAnyQuestResolvedWith and subscribes directly on the outcome tag channel (Phase 6a
						// outcome-channel publish target). Authored by the declarative PrerequisiteOutcome node;
						// no quest-tag context required. Distinct from Leaf_Resolution which is quest-keyed.
						// Appended at the end so existing assets stamped with int values 0–7 continue to deserialize.
};

/**
 * The role a given FPrerequisiteExpressionNode field plays FOR A SPECIFIC Type. A leaf node is a tagged union - the
 * same physical field means different things (or nothing) depending on Type, and one field's meaning can even depend
 * on a sibling (LeafTag is a live mirror fact only for Leaf_Path + bResettableRead). This enum names each role so a
 * consumer - the data-table schema generator, a bulk-editor, a translator, or validation - knows what a field VALUE
 * means for a row of a given type, not merely that it is set.
 */
enum class EPrereqLeafFieldRole : uint8
{
	Unused,                   // not read for this Type
	FactChannel,              // LeafTag: a live WorldState fact channel the runtime queries (Leaf)
	BridgeDisplayOnly,        // LeafTag: editor-side Prereq-Examiner bridge tag; runtime IGNORES it
	MirrorFact,               // LeafTag: per-run mirror fact the runtime reads (Leaf_Path + bResettableRead only)
	QuestScope,               // LeafQuestTag: the source quest the check is scoped to
	OutcomeMatch,             // LeafOutcomeTag: a quest-scoped match criterion
	OutcomeMatchAndChannel,   // LeafOutcomeTag: match criterion AND subscribe channel, context-free (Leaf_Outcome)
	SourceMatch,              // LeafSource: the quest that has to have led into the scoped one (Leaf_Entry)
	PathMatch,                // LeafPathIdentity: the specific authored path the resolution must match
	ResettableSelect,         // bResettableRead: selects mirror-fact vs registry read (Leaf_Path)
	Children,                 // ChildIndices: combinator operands
};

/**
 * Per-Type field-role map for FPrerequisiteExpressionNode - the ONE authoritative statement of which fields a leaf of
 * a given Type populates and what each means. This is the machine-readable form of the per-Type field-presence that
 * the evaluator enforces (by guarding every read) and the builders enforce (by setting only the right fields). Adding
 * a leaf Type means adding one row here; every consumer (schema generation, validation, docs) then picks it up.
 */
struct FPrereqLeafFieldContract
{
	EPrereqLeafFieldRole LeafTag          = EPrereqLeafFieldRole::Unused;
	EPrereqLeafFieldRole LeafQuestTag     = EPrereqLeafFieldRole::Unused;
	EPrereqLeafFieldRole LeafOutcomeTag   = EPrereqLeafFieldRole::Unused;
	EPrereqLeafFieldRole LeafPathIdentity = EPrereqLeafFieldRole::Unused;
	EPrereqLeafFieldRole LeafSource       = EPrereqLeafFieldRole::Unused;
	EPrereqLeafFieldRole ResettableRead   = EPrereqLeafFieldRole::Unused;
	EPrereqLeafFieldRole ChildIndices     = EPrereqLeafFieldRole::Unused;
};

/**
 * Returns the authoritative field-role contract for a given leaf/combinator Type. Single source of truth for the
 * per-Type field-presence matrix - consumed by the Phase-2 table schema, validation, and docs.
 */
SIMPLEQUEST_API FPrereqLeafFieldContract GetPrereqFieldContract(EPrerequisiteExpressionType Type);

USTRUCT(Blueprintable)
struct SIMPLEQUEST_API FPrerequisiteExpressionNode
{
	GENERATED_BODY()

	UPROPERTY() EPrerequisiteExpressionType Type = EPrerequisiteExpressionType::Always;

	/**
	 * Per-Type role varies - see GetPrereqFieldContract(Type). Live WorldState fact for Leaf; editor-only bridge tag
	 * for Leaf_Resolution/Leaf_Path (runtime ignores it); the per-run mirror fact the runtime reads for Leaf_Path when
	 * bResettableRead.
	 */
	UPROPERTY() FGameplayTag LeafTag;

	/**
	 * Source quest tag for Type=Leaf_Resolution, Type=Leaf_Entry, and Type=Leaf_Path. The runtime evaluator
	 * dispatches on Type to decide which UQuestStateSubsystem method to query: HasResolvedWith for resolution
	 * leaves (outcome-keyed), HasEnteredFrom for entry leaves, HasResolvedAtPath for path leaves (path-keyed).
	 * Stamped by the compiler from the source content node's compiled tag.
	 */
	UPROPERTY() FGameplayTag LeafQuestTag;

	/**
	 * Outcome tag for Type=Leaf_Resolution, Type=Leaf_Entry, and Type=Leaf_Outcome. NOT populated for
	 * Type=Leaf_Path - path leaves are path-keyed via LeafPathIdentity, not outcome-keyed. For Leaf_Outcome
	 * this is both the match criterion AND the subscribe channel (Phase 6a outcome-channel publish target).
	 * Empty on a Leaf_Entry for a Start pin that takes any outcome of its source.
	 */
	UPROPERTY() FGameplayTag LeafOutcomeTag;

	/**
	 * Path identity for Type=Leaf_Path. Matches the source content node's output pin name (the pin's PathIdentity).
	 * Stamped by the compiler from the wired pin. NOT populated for any other leaf type.
	 */
	UPROPERTY() FName LeafPathIdentity;

	/**
	 * Type=Leaf_Entry only: the compiled tag of the quest a Start pin takes its signal from. The leaf is met once that quest has led into
	 * LeafQuestTag. None for Entered, which any source meets, and in data compiled before this field existed.
	 */
	UPROPERTY() FName LeafSource;

	/**
	 * Type=Leaf_Path only: when true this leaf reads its per-run mirror fact (the LeafTag projection in WorldState)
	 * instead of the append-only resolution registry, so the gate re-gates after a resettable-scoped node is reset
	 * on replay. Stamped by the compiler from the resolved node's effective Resettable Replay setting. Default false
	 * - registry-read / permanent - which is also how pre-existing serialized expressions deserialize (back-compat).
	 */
	UPROPERTY() bool bResettableRead = false;

	UPROPERTY() TArray<int32> ChildIndices;
};


/**
 * Per-leaf evaluation result. One entry per Leaf node in the tree, in the order CollectLeafTags walks them.
 * Designers reading this can map each leaf back to its source content node via tag matching against compiled
 * ContextualTag hierarchy. Used by FQuestPrereqStatus.
 */
USTRUCT(BlueprintType)
struct SIMPLEQUEST_API FQuestPrereqLeafStatus
{
	GENERATED_BODY()

	/**
	 * Identifier for this leaf, composed differently per leaf kind - a fact tag for fact and path leaves, the source
	 * quest tag for entry leaves, the outcome tag for context-free ones. Use SourceQuestTag / SourcePathIdentity to
	 * correlate a leaf with the graph that authored it; this field is for display and for existing blocker APIs.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "Prereq")
	FGameplayTag LeafTag;

	/**
	 * The content node this leaf reads from, for the kinds that name one. Lets a consumer group leaves by source
	 * without parsing LeafTag. Invalid for raw-fact and context-free outcome leaves.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "Prereq")
	FGameplayTag SourceQuestTag;

	/** The completion path required on SourceQuestTag, for path leaves. NAME_None for every other kind. */
	UPROPERTY(BlueprintReadOnly, Category = "Prereq")
	FName SourcePathIdentity;

	/**
	 * Whether this leaf's condition currently holds. Evaluated against whichever layer the leaf reads - the per-run
	 * mirror fact for resettable path leaves, the resolution registry for permanent ones.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "Prereq")
	bool bSatisfied = false;
};

/**
 * Snapshot of a prerequisite expression's evaluation. Carries both the overall result and per-leaf detail so
 * designer-facing UI (giver indicators, dialogue dynamic text) can render contextual information about what
 * the player still needs to do.
 *
 * Built by FPrerequisiteExpression::EvaluateWithLeafStatus. FQuestActivatedEvent and FQuestPrereqStatusFlippedEvent carry one,
 * and the activation-blocker query API reads one for the PrereqUnmet case.
 */
USTRUCT(BlueprintType)
struct SIMPLEQUEST_API FQuestPrereqStatus
{
	GENERATED_BODY()

	/** True if the expression has no wired prereqs - trivially satisfiable. When true, Leaves is empty. */
	UPROPERTY(BlueprintReadOnly, Category = "Prereq")
	bool bIsAlways = true;

	/** Overall expression evaluation. True when bIsAlways is true, or when the wired expression evaluates true. */
	UPROPERTY(BlueprintReadOnly, Category = "Prereq")
	bool bSatisfied = true;

	/** Per-leaf evaluation. Empty when bIsAlways is true; otherwise one entry per Leaf node in the tree. */
	UPROPERTY(BlueprintReadOnly, Category = "Prereq")
	TArray<FQuestPrereqLeafStatus> Leaves;
};

/**
 * Per-leaf descriptor used by FPrerequisiteExpression::CollectLeaves to expose subscription-relevant identity for
 * each leaf with type discrimination. Plain (non-USTRUCT): only used internally by subscription wiring.
 *
 *  - Type=Leaf				-   FactTag is the WorldState fact to subscribe via FWorldStateFactAddedEvent /
 *								FWorldStateFactRemovedEvent on its tag channel.
 *  - Type=Leaf_Resolution	-	LeafQuestTag is the channel for FQuestResolutionRecordedEvent. LeafOutcomeTag
 *								is the match criterion: handler re-evaluates whether the quest has resolved with
 *								that outcome on any path. Legacy - no current authoring path emits this.
 *  - Type=Leaf_Entry		-	LeafQuestTag is the channel for FQuestEntryRecordedEvent. Handler re-evaluates
 *								whether the quest has been entered from the leaf's source with its outcome.
 *  - Type=Leaf_Path		-	LeafQuestTag is the channel for FQuestResolutionRecordedEvent (same channel as
 *								Leaf_Resolution). LeafPathIdentity is the match criterion: handler re-evaluates
 *								whether the quest has resolved through that specific authored path.
 *  - Type=Leaf_Outcome	-	LeafOutcomeTag is BOTH the channel (Phase 6a outcome-channel publish target for
 *								FQuestResolutionRecordedEvent) AND the match criterion. Context-free - no
 *								LeafQuestTag scoping; handler re-evaluates whether any quest has resolved with
 *								that outcome (or any descendant via gameplay-tag hierarchy).
 */
struct FPrereqLeafDescriptor
{
	EPrerequisiteExpressionType Type = EPrerequisiteExpressionType::Always;
	FGameplayTag FactTag;
	FGameplayTag LeafQuestTag;
	FGameplayTag LeafOutcomeTag;
	FName LeafPathIdentity;
	bool bResettableRead = false;		// Leaf_Path only: leaf reads/subscribes the per-run mirror fact, not the registry
};

/**
 * Three-valued result for prerequisite evaluation.
 *
 * Indeterminate is NOT a failure. It means an input could not be read - currently, because an advancement hold names
 * the quest a leaf depends on, so that leaf's consequences have not been released yet. The distinction only changes
 * an answer inside Or: "A or B" with A indeterminate and B satisfied is SATISFIED, because B satisfies it on its own.
 * Collapsing indeterminate to unsatisfied would block that, and blocking a branch that genuinely holds is a wrong
 * answer rather than a conservative one.
 *
 * (Satisfied / Unsatisfied rather than True / False because UnrealHeaderTool rejects those names at any casing.)
 */
UENUM(BlueprintType)
enum class EPrereqTriState : uint8
{
	Unsatisfied,
	Satisfied,
	Indeterminate
};

USTRUCT(Blueprintable)
struct SIMPLEQUEST_API FPrerequisiteExpression
{
	GENERATED_BODY()

	UPROPERTY() TArray<FPrerequisiteExpressionNode> Nodes;
	UPROPERTY() int32 RootIndex = 0;

	bool IsAlways() const { return Nodes.IsEmpty(); }

	bool Evaluate(const UWorldStateSubsystem* WorldState, const UQuestStateSubsystem* StateSubsystem) const;

	FQuestPrereqStatus EvaluateWithLeafStatus(const UWorldStateSubsystem* WorldState, const UQuestStateSubsystem* StateSubsystem) const;

	/**
	 * Evaluates with some leaves treated as unreadable rather than false.
	 *
	 * IsSourceHeld is asked about each leaf's SOURCE QUEST - the quest whose completion the leaf reads. A leaf with no
	 * single source (Leaf_Outcome asks "has ANY quest resolved with this outcome") can never be held, because there is
	 * nothing to attribute the hold to. That is a real limit and it is correct: a context-free leaf is not downstream
	 * of anything in particular.
	 *
	 * The predicate keeps this type free of any knowledge of holds. It models "this input is unavailable", which is a
	 * reasonable thing for an evaluator to express regardless of what makes it unavailable.
	 */
	EPrereqTriState EvaluateWithHolds(const UWorldStateSubsystem* WorldState, const UQuestStateSubsystem* StateSubsystem, const TFunctionRef<bool(FGameplayTag)>& IsSourceHeld) const;

	void CollectLeafTags(TArray<FGameplayTag>& OutTags) const;

	void CollectLeaves(TArray<FPrereqLeafDescriptor>& OutLeaves) const;

	/**
	 * Builder methods. Return the index of the new node so callers can wire combinator children and set RootIndex.
	 * Use these instead of constructing FPrerequisiteExpressionNode by hand. Keeps per-leaf-kind field combinations
	 * consistent (Type + LeafTag for Leaf; Type + LeafQuestTag + LeafOutcomeTag + bridge LeafTag for
	 * Leaf_Resolution; Type + LeafQuestTag + LeafSource + LeafOutcomeTag for Leaf_Entry). Future leaf-kinds drop in as one
	 * new method here + one branch in the evaluator + one branch in the subscription helper.
	 */
	int32 AddAlways();
	int32 AddFactLeaf(const FGameplayTag& FactTag);
	int32 AddResolutionLeaf(FName NodeTagName, const FGameplayTag& OutcomeTag);
	int32 AddPathLeaf(FName NodeTagName, FName PathIdentity, bool bResettable = false);
	int32 AddEntryLeaf(FName NodeTagName, const FGameplayTag& OutcomeTag, FName SourceTagName = NAME_None);
	int32 AddOutcomeLeaf(const FGameplayTag& OutcomeTag);
	int32 AddCombinator(EPrerequisiteExpressionType Type);  // expects And or Or; child indices wired by caller
	int32 AddNot();                                         // child index wired by caller via AddCombinatorChild
	void  AddCombinatorChild(int32 ParentIndex, int32 ChildIndex);

private:
	bool EvaluateNode(int32 NodeIndex, const UWorldStateSubsystem* WorldState, const UQuestStateSubsystem* StateSubsystem) const;
	void CollectLeafTagsFromNode(int32 NodeIndex, TArray<FGameplayTag>& OutTags) const;
	void CollectLeavesFromNode(int32 NodeIndex, TArray<FPrereqLeafDescriptor>& OutLeaves) const;
	EPrereqTriState EvaluateNodeWithHolds(int32 NodeIndex, const UWorldStateSubsystem* WorldState, const UQuestStateSubsystem* StateSubsystem, const TFunctionRef<bool(FGameplayTag)>& IsSourceHeld) const;

public:
	void DebugDumpTo(TArray<FString>& OutLines, int32 NodeIndex = -1, int32 Depth = 0) const;
};


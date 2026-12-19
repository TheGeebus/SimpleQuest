// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "EdGraph/EdGraphNode.h"
#include "QuestlineNodeBase.generated.h"

enum class EQuestPinRole : uint8;
/**
 * Abstract base for all questline graph editor nodes. Provides the self-describing classification interface that
 * FQuestlineGraphTraversalPolicy dispatches to.
 *
 * Override the classification virtuals in concrete node subclasses to participate in schema validation and graph traversal
 * without modifying the policy. Extension plugins add new node types by subclassing this and overriding the relevant method.
 *
 * @see FQuestlineGraphTraversalPolicy
 */
UCLASS(Abstract)
class SIMPLEQUESTEDITOR_API UQuestlineNodeBase : public UEdGraphNode
{
	GENERATED_BODY()

public:
	static bool CanEditInGraph(const UEdGraphNode* Node);

	/**
	 * Returns the semantic role played by the given pin on this node. Base-class default maps the codebase's inline
	 * pin-name literals to roles (Activate→ExecIn, Forward→ExecForwardOut, Condition_N→PrereqIn, etc.). Override on
	 * node classes whose pin names don't conform to the defaults (e.g., Knot's KnotIn/KnotOut).
	 */
	virtual EQuestPinRole GetPinRole(const UEdGraphPin* Pin) const;

	/** Returns the first pin on this node matching the given role, or nullptr. */
	UEdGraphPin* GetPinByRole(EQuestPinRole Role) const;
	
	/** Returns the role of a pin whose owning node is a UQuestlineNodeBase; None otherwise (or on null input). */
	static EQuestPinRole GetPinRoleOf(const UEdGraphPin* Pin);
	
	/** Returns the first pin on Node matching Role if Node is a UQuestlineNodeBase. Null on mismatch or absence. */
	static UEdGraphPin* FindPinByRole(const UEdGraphNode* Node, EQuestPinRole Role);

	/** Appends every pin on this node matching the given role into OutPins. */
	void GetPinsByRole(EQuestPinRole Role, TArray<UEdGraphPin*>& OutPins) const;
	
	/** Returns true if this node is a questline exit terminal (success or failure). Default: false. */
	virtual bool IsExitNode() const { return false; }

	/** Returns true if this node is a questline content node (Quest, Leaf, LinkedQuestline). Default: false. */
	virtual bool IsContentNode() const { return false; }

	/** Returns true if this node should be traversed through transparently (i.e., a reroute/knot). Default: false. */
	virtual bool IsPassThroughNode() const { return false; }

	/** Returns true if this node is a utility/flow-control node (SetBlocked, ClearBlocked, GroupSignal, etc.). Default: false. */
	virtual bool IsUtilityNode() const { return false; }

	virtual FText GetPinDisplayName(const UEdGraphPin* Pin) const override;
	virtual void GetNodeContextMenuActions(UToolMenu* Menu, UGraphNodeContextMenuContext* Context) const override;
	virtual bool CanCreateUnderSpecifiedSchema(const UEdGraphSchema* Schema) const override;
	virtual void PostEditUndo() override;

	/**
	 * Lifecycle overrides that regenerate QuestGuid on placement / duplication / paste. Promoted from
	 * UQuestlineNode_ContentBase so every editor node type - content nodes, utility nodes, portal entry/exit
	 * nodes - gets a uniform stable identity. Subclasses that override these MUST call Super first so the
	 * fresh GUID lands before any subclass-specific work runs (e.g., ContentBase's label-uniqueness sweep
	 * reads QuestGuid for collision checks against siblings' guids during the same paste batch).
	 */
	virtual void PostPlacedNewNode() override;
	virtual void PostDuplicate(bool bDuplicateForPIE) override;
	virtual void PostPasteNode() override;
	void AssignPastedIdentity(bool bClearImportKeys = true);
	FGuid TakePrePasteQuestGuid();
	FGuid FinalizeAssetDuplicateIdentity();
	
	/**
	 * Auto-wire a newly-placed node to the pin the user dragged from. Walks candidate pins on this node in priority order matching
	 * natural semantic pairing - outcome output prefers Activate input, prereq output prefers Prerequisites, deactivated output
	 * prefers Deactivate - and attaches to the first candidate CanCreateConnection accepts. Silent on failure.
	 */
	virtual void AutowireNewNode(UEdGraphPin* FromPin) override;

	/**
	 * Called during AutowireNewNode when the drag source is a deactivation-flavored pin (QuestDeactivated output or QuestDeactivate
	 * input). Override on nodes that support optional deactivation pins to ensure those pins exist before the auto-wire candidate
	 * walk runs. Default: no-op.
	 */
	virtual void EnsureDeactivationPinsForAutowire() {}

	/**
	 * Makes this node's pins match its data: outcome pins, AND/OR condition pins, the optional deactivation pins, or whatever
	 * else a node derives from its properties. A wired pin the data no longer calls for stays on the node as a stale pin, so
	 * no wire is dropped without the designer seeing it; Remove Stale Pins clears it. Runs on Refresh Nodes and on paste,
	 * through ReconstructNode, and after the importer restores a node's properties. Default: no-op. Overrides call Super first.
	 */
	virtual void RefreshPinsFromData() {}

	/**
	 * Refresh Nodes, and paste: records the node for undo, runs RefreshPinsFromData, then removes any stale pin with no wires.
	 * A wired stale pin stays until its wires are gone or Remove Stale Pins clears it.
	 */
	virtual void ReconstructNode() override;

	/** Returns true if this node has any orphaned (stale) pins. */
	bool HasStalePins() const;

	/** Breaks all links on orphaned pins and removes them from the node. */
	void RemoveStalePins();
	
	/**
	 * Stable per-placement identity for this editor node. Generated fresh on PostPlacedNewNode / PostDuplicate /
	 * PostPasteNode (via the overrides above), regenerated on Ctrl-D / paste so every placement carries a unique
	 * GUID. Promoted from UQuestlineNode_ContentBase to UQuestlineNodeBase so that all editor node types (content,
	 * utility, portal) share the same stable identity surface - required by F.3's cascade event ID, which keys
	 * wrapper completion dedupe against the originating node's GUID. Never hand-edited.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Quest")
	FGuid QuestGuid;
	
	/**
	 * The original row key from an imported source, when it was a semantic identifier (a studio's "kill_boss") rather than
	 * one of our exported GUIDs. Populated at import from the source's key column; empty for hand-authored nodes and for
	 * round-tripped nodes whose key already was a GUID. Read by reverse-export so the studio's key column comes back verbatim
	 * instead of the (un-invertible) GUID its identity hashes to. Provenance only - never drives identity or wiring.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Quest")
	FString ImportSourceKey;
	
protected:
	// The engine invokes PostPasteNode before the editor gets the complete imported selection.
	FGuid PrePasteQuestGuid;
	TOptional<FGuid> PreDuplicateQuestGuid;
	bool bAssetDuplicateIdentityFinalized = false;
	/**
	 * Syncs this node's pins of a category to match DesiredPinNames. See FSimpleQuestEditorUtilities::SyncPinsByCategory for
	 * full contract - pins are added/orphaned/removed to converge on the desired set, and the final pin order within the
	 * category matches DesiredPinNames so toggle-off-then-on returns a pin to its original position. Callers control ordering
	 * by sorting DesiredPinNames as appropriate (alphabetical for outcome-style pins, ordinal for Condition_N-style pins).
	 *
	 * Calls Modify() and NotifyGraphChanged() only when something actually changed. No-ops cleanly.
	 *
	 * @param Direction              Pin direction to operate on.
	 * @param PinCategory            Pin category to sync.
	 * @param DesiredPinNames        Authoritative final order of pins in this category. Existing pins are rewritten to match.
	 * @param InsertBeforeCategories Categories before which newly-added pins are inserted. Pass empty to append at the end.
	 */
	void SyncPinsByCategory(EEdGraphPinDirection Direction, FName PinCategory, const TArray<FName>& DesiredPinNames, const TSet<FName>& InsertBeforeCategories = {});

	static bool SortPinsAlphabetically(const FName& A, const FName& B) { return A.Compare(B) < 0; }
};

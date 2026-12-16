// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "GameplayTagContainer.h"
#include "Components/SimpleCoreObserverComponent.h"
#include "Settings/SimpleQuestEditorVisualSettings.h"

// ---- Wire colors ----
#define SQ_ED_WIRE_ACTIVATION		(GetDefault<USimpleQuestEditorVisualSettings>()->ActivationWireColor)
#define SQ_ED_WIRE_PREREQUISITE		(GetDefault<USimpleQuestEditorVisualSettings>()->PrerequisiteWireColor)
#define SQ_ED_WIRE_OUTCOME			(GetDefault<USimpleQuestEditorVisualSettings>()->OutcomeWireColor)
#define SQ_ED_WIRE_DEACTIVATION		(GetDefault<USimpleQuestEditorVisualSettings>()->DeactivationWireColor)
#define SQ_ED_WIRE_STALE			(GetDefault<USimpleQuestEditorVisualSettings>()->StaleWireColor)

// ---- Pin colors ----
#define SQ_ED_PIN_DEFAULT			(GetDefault<USimpleQuestEditorVisualSettings>()->DefaultPinColor)

// ---- Node title colors ----
#define SQ_ED_NODE_ENTRY			(GetDefault<USimpleQuestEditorVisualSettings>()->EntryNodeColor)
#define SQ_ED_NODE_EXIT_ACTIVE		(GetDefault<USimpleQuestEditorVisualSettings>()->ExitNodeActiveColor)
#define SQ_ED_NODE_EXIT_INACTIVE	(GetDefault<USimpleQuestEditorVisualSettings>()->ExitNodeInactiveColor)
#define SQ_ED_NODE_QUEST			(GetDefault<USimpleQuestEditorVisualSettings>()->QuestNodeColor)
#define SQ_ED_NODE_STEP				(GetDefault<USimpleQuestEditorVisualSettings>()->StepNodeColor)
#define SQ_ED_NODE_LINKED			(GetDefault<USimpleQuestEditorVisualSettings>()->LinkedQuestlineGraphNodeColor)
#define SQ_ED_NODE_ACTIVATE_GROUP   (GetDefault<USimpleQuestEditorVisualSettings>()->ActivateGroupNodeColor)
#define SQ_ED_NODE_PREREQ_GROUP		(GetDefault<USimpleQuestEditorVisualSettings>()->PrerequisiteGroupNodeColor)
#define SQ_ED_NODE_UTILITY			(GetDefault<USimpleQuestEditorVisualSettings>()->UtilityNodeColor)

// ---- Group Examiner ----
#define SQ_ED_EXAMINER_GROUP_SETTER (GetDefault<USimpleQuestEditorVisualSettings>()->ExaminerGroupSetterColor)
#define SQ_ED_EXAMINER_GROUP_GETTER (GetDefault<USimpleQuestEditorVisualSettings>()->ExaminerGroupGetterColor)

#define SQ_ED_HOVER_HIGHLIGHT       (GetDefault<USimpleQuestEditorVisualSettings>()->HoverHighlightColor)


class UQuestObjective;
class UQuestlineGraph;
struct FQuestTagRedirectTransaction;
class UQuestlineNode_Step;
class UQuestlineNode_ContentBase;
class UK2Node_CompleteObjectiveWithOutcome; 
class FQuestlineGraphEditor;
class USimpleCoreObserverComponent;

struct FConnectionParams;
struct FGraphPanelPinConnectionFactory;
struct FToolMenuSection;
struct FGameplayTag;
struct FGroupExaminerTopology;
struct FPrereqExaminerTree;


/**
 * Output of DiscoverObjectivePaths: a completion path's two orthogonal axes, carried separately.
 *
 * Identity is the ROUTING id - which output branch of the node this is. Always present, always the routing key
 * (NextNodesByPath etc.). For a static placement it is the outcome tag's full name; for a dynamic placement it is
 * the authored PathName or an auto-numbered "Dynamic N".
 *
 * Outcome is the OUTCOME - the gameplay result the branch represents - as a real FGameplayTag, valid ONLY when the
 * path is statically named by a registered tag. Invalid for dynamic placements (the runtime outcome isn't known at
 * author time) and for the any-outcome route (there is no outcome). So Outcome.IsValid() answers "is this a
 * registered-tag path" directly.
 */
struct FObjectivePathDescriptor
{
	FName Identity;
	FGameplayTag Outcome;

	/** Convenience: a path is a registered-tag path exactly when it carries a valid outcome tag. */
	bool IsRegisteredTag() const { return Outcome.IsValid(); }

	bool operator==(const FObjectivePathDescriptor& Other) const { return Identity == Other.Identity; }
};

class FSimpleQuestEditorUtilities
{
	
public:
	/**
	 * Sanitizes a designer-entered label into a valid Gameplay Tag segment. Trims whitespace, replaces any character that is not
	 * alphanumeric or underscore with an underscore.
	 */
	static FString SanitizeQuestlineTagSegment(const FString& InLabel);
	static FName MakeAuthoredNodeTagName(const UQuestlineNode_ContentBase& Node, const FString& ProposedLabel,
		const UQuestlineGraph* SourceAsset = nullptr);
	static bool IsReservedTagRenameSource(FName Tag);

	/**
	 * Returns the leaf segment of a dotted tag name (everything after the last '.'), display-formatted.
	 */
	static FText GetTagLeafLabel(FName TagName);

	/**
	 * Strips the SimpleQuest.Outcome. prefix, preserving any sub-hierarchy the designer authored (so "Combat.Won" and
	 * "Social.Won" stay distinct). Falls back to GetTagLeafLabel for non-outcome tags. This is the ONE rendering of an
	 * outcome tag - node pins, the Prereq Examiner, and the mapping panel's qualifier picker all read identically.
	 */
	static FText GetOutcomeLabel(FName TagName);

	/**
	 * The output pin CATEGORY an edge verb leaves from - the inverse of the export's category->verb rendering. One
	 * definition, so the import's pin resolution and the export's wire-binding inversion can never disagree on the mapping.
	 */
	static FName PinCategoryForEdgeVerb(const FString& Verb);
	
	/**
	 * Tells the editor a graph and every graph nested inside it have changed, so open panels redraw. Needed by anything
	 * that mutates a graph's Nodes array directly rather than through UEdGraph::AddNode / RemoveNode, which notify on
	 * their own - a reparent has to, because AddNode asserts the node's outer already matches and that is only true
	 * after the Rename.
	 */
	static void NotifyGraphAndDescendants(UEdGraph* Graph);

	/**
	 * Collects unique OutcomeTags from all Exit nodes in a graph. Returns the tag names suitable for passing directly to SyncPinsByCategory.
	 */
	static TArray<FName> CollectExitOutcomeTagNames(const UEdGraph* Graph);

	/**
	 * Discovers possible outcome tags for an objective class. Scans the class's Blueprint graphs for UK2Node_CompleteObjectiveWithOutcome
	 * instances; falls back to the CDO's GetPossibleOutcomes() virtual for classes where neither K2 nodes nor ObjectiveOutcome UPROPERTYs apply.
	 */
	static TArray<FObjectivePathDescriptor> DiscoverObjectivePaths(TSubclassOf<UQuestObjective> ObjectiveClass);
	
	/**
	 * Reconstructs the compiled gameplay tag for a step node by walking the graph hierarchy (Step → Quest → QuestlineGraph).
	 * Returns an invalid tag if the graph hasn't been compiled yet or the step label is empty.
	 */
	static FGameplayTag ReconstructStepTag(const UQuestlineNode_Step* StepNode);

	/**
	 * Finds actors in loaded editor worlds whose QuestTriggerComponent watches the given step tag. Returns actor editor labels,
	 * sorted alphabetically.
	 */
	static TArray<FString> FindActorNamesWatchingTag(const FGameplayTag& StepTag);

	/**
	 * Reconstructs the compiled tag for the parent quest containing this step. Returns invalid if the step is at the top
	 * level (no parent quest node).
	 */
	static FGameplayTag ReconstructParentQuestTag(const UQuestlineNode_Step* StepNode);

	/**
	 * Finds actors in loaded editor worlds whose QuestGiverComponent gives the given quest tag. Returns actor editor labels,
	 * sorted alphabetically.
	 */
	static TArray<FString> FindActorNamesGivingTag(const FGameplayTag& QuestTag);

	/**
	 * Paired entry produced by the contextual-query helpers: an actor name + the display name of the outer questline
	 * asset whose contextual inlining of this node the actor is linked to. Applies to givers, observers, or any future
	 * actor-per-tag contextual surface.
	 */
	struct FQuestContextualActor
	{
		FString ActorName;
		FText OuterAssetDisplayName;
	};

	/**
	 * Where a stale tag reference was found. Drives type-aware navigation in the Stale Quest Tags panel
	 * (Find/Frame for live actors vs. Open Blueprint for CDOs vs. Open Level for unloaded sublevels) and
	 * lets the commandlet group its summary output by source category.
	 */
	enum class EStaleQuestTagSource : uint8
	{
		LoadedLevelInstance,    // live actor in a loaded editor world (Tier 1 default)
		ActorBlueprintCDO,      // authored on the CDO of an Actor Blueprint (Tier 2)
		UnloadedLevelInstance   // actor in an unloaded sublevel (Tier 2; sync-loaded for the scan)
	};

	/**
	 * Scope flags for CollectStaleQuestTagEntries. Each surface is independently toggled so callers can opt
	 * into the cost they want - Tier 1's panel sticks with loaded-levels-only for instant designer feedback;
	 * the "Full Project Scan" button + the commandlet enable everything for pre-flight validation.
	 */
	struct FStaleTagScanScope
	{
		bool bLoadedLevels       = true;   // walks GEditor->GetWorldContexts editor worlds; Tier 1 baseline
		bool bActorBlueprintCDOs = false;  // iterates UBlueprint AR assets, scans generated-class CDOs
		bool bUnloadedLevels     = false;  // iterates UWorld AR assets, sync-loads each, scans actors

		/**
		 * Comprehensive scan toggle for World Partition levels. Default = true (sync-load every WP actor and
		 * scan it). Set to false to opt into a class-filter optimization that pre-builds the set of actor
		 * classes known to author a quest role component and skips WP descriptors whose class isn't
		 * in the set. Filter is fast on large WP levels but misses the rare case where a designer adds a
		 * quest component to a single placed actor instance (per-instance, not on the BP). Comprehensive
		 * mode catches that - recommended unless WP scan latency becomes a real problem.
		 *
		 * No effect on non-WP unloaded levels (those always do a full PersistentLevel walk) or on Tier 1
		 * loaded-level scope.
		 */
		bool bComprehensiveWPScan = true;
	};

	/**
	 * What a scan could NOT look at. Scope says what a caller asked to have scanned; coverage says what actually loaded.
	 * A scan that skipped part of the project has not shown that part to be clean, so a caller reporting a verdict - the
	 * commandlet's exit code above all - has to tell "nothing found" from "nothing found in what loaded".
	 */
	struct FStaleTagScanCoverage
	{
		int32 WorldLoadFailures     = 0;   // umaps the Asset Registry lists that would not load (the unloaded-levels surface)
		int32 BlueprintLoadFailures = 0;   // actor Blueprints that would not load or have no generated class (the CDO surface)

		bool IsComplete() const { return WorldLoadFailures == 0 && BlueprintLoadFailures == 0; }
	};

	/**
	 * One stale tag reference surfaced by the Stale Quest Tags scan. Carries everything the panel needs to
	 * render the row (labels) and perform navigation/clear, plus a Source discriminator + PackagePath so
	 * Tier 2 entries (BP CDOs, unloaded levels) can be distinguished from Tier 1 loaded-level instances.
	 *
	 * Field semantics by Source:
	 *   LoadedLevelInstance   - Actor + Component live; PackagePath = Actor's level package; FieldLabel + StaleTag as before.
	 *   ActorBlueprintCDO     - Actor = the BP-generated-class CDO (cast to AActor); Component = CDO's component; PackagePath = BP asset path.
	 *   UnloadedLevelInstance - Actor + Component point into a transiently-loaded world; PackagePath = umap path.
	 *                           Note: weak ptrs may go stale after the scan if the world is GC'd; treat them as
	 *                           "valid only during this scan, use PackagePath for navigation."
	 */
	struct FStaleQuestTagEntry
	{
		TWeakObjectPtr<AActor>							Actor;
		TWeakObjectPtr<USimpleCoreObserverComponent>	Component;
		FString											FieldLabel;
		FGameplayTag									StaleTag;
		EStaleQuestTagSource							Source = EStaleQuestTagSource::LoadedLevelInstance;
		FString											PackagePath;  // long package name; used for nav even if weak ptrs go stale
	};

	/**
	 * One tokenized diagnostic from a project validation pass. Owns its own FTokenizedMessage so the editor can batch
	 * results into a MessageLog page without having to re-run the scan per opener.
	 */
	struct FQuestTagValidationDiagnostic
	{
		TSharedRef<FTokenizedMessage> Message;
		EMessageSeverity::Type Severity;

		FQuestTagValidationDiagnostic(TSharedRef<FTokenizedMessage> InMessage, EMessageSeverity::Type InSeverity)
			: Message(MoveTemp(InMessage)), Severity(InSeverity) {}
	};

	/**
	 * Aggregate return from ValidateProjectPrereqTags. ErrorCount / WarningCount map 1:1 to Diagnostics' severities -
	 * callers use them for toast formatting without re-iterating the message list.
	 */
	struct FQuestTagValidationResult
	{
		TArray<FQuestTagValidationDiagnostic> Diagnostics;
		int32 ErrorCount = 0;
		int32 WarningCount = 0;
	};

	/**
	 * Finds givers attached to this node's CONTEXTUAL inlined compiled tags, i.e., tags emitted by OUTER questline assets
	 * that LinkedQuestline-reference this node's home asset at any depth. Walks the Asset Registry's CompiledQuestTags AR
	 * tag on every questline asset except the home asset, matching by literal-dot-prefixed suffix on the node's relative
	 * path (everything past "SimpleQuest.Questline.<HomeQuestlineID>."). AR reads only, no sync-load. Home-asset skip avoids
	 * double-counting entries already surfaced via FindActorNamesGivingTag on the node's standalone compiled tag.
	 *
	 * Outer asset display name sources from the DisplayName AR tag when present, falling back to the asset short name.
	 * Results sorted by (OuterAssetDisplayName, ActorName) and deduped on that pair.
	 */
	static TArray<FQuestContextualActor> FindContextualGiversForNode(const UQuestlineNode_ContentBase* ContentNode);

	/**
	 * Scans the Asset Registry for other questline assets whose CompiledQuestTags list contains an entry that ends with
	 * this node's relative path (post home-ID prefix strip). Returns the matching runtime tags - i.e., the contextual
	 * nested variants of this node's tag under every OUTER asset that LinkedQuestline-references the home, directly or
	 * through intermediate assets. Empty when the node is used only in its own asset.
	 */
	static TArray<FGameplayTag> CollectContextualNodeTagsForEditorNode(const UQuestlineNode_ContentBase* ContentNode);
	
	/**
	 * Same walk as FindContextualGiversForNode, but resolves QuestTriggerComponent observers per contextual tag instead of
	 * givers. Surfaces target actors whose StepTagsToTrigger include one of the node's contextual inlined tags - the
	 * equivalent of the standalone FindActorNamesWatchingTag path for the cross-graph case.
	 */
	static TArray<FQuestContextualActor> FindContextualObserversForNode(const UQuestlineNode_ContentBase* ContentNode);

	/**
	 * Walks any UObject's top-level UPROPERTYs and rewrites FGameplayTag or FGameplayTagContainer field values whose
	 * stored tag name appears as an OldTagName in Renames. Returns the number of individual field swaps performed.
	 *
	 * Generic reflection sweep - covers FGameplayTag and FGameplayTagContainer UPROPERTYs on any UObject regardless of
	 * class. Used as the shared implementation behind ApplyTagRenamesToLoadedBlueprintCDOs (CDO healing) and
	 * ApplyTagRenamesToLoadedWorlds (actor + component healing), and available to adopter custom code that needs the
	 * same generic sweep on bespoke UObjects.
	 *
	 * Does NOT descend into nested USTRUCTs, TMap with FGameplayTag keys / values, TArray of FGameplayTag elements,
	 * or FInstancedStruct interiors. Specialty cases (e.g., TMap with FGameplayTag keys) need per-class handling via
	 * USimpleCoreObserverComponent::ApplyTagRenames overrides that call Super and add the specialty work.
	 */
	static int32 ApplyTagRenamesToObject(UObject* Object, const TMap<FName, FName>& Renames);

	/**
	 * Walks loaded editor worlds and applies tag renames to actors and their components. For each loaded actor:
	 * (1) reflection sweep over the actor's own FGameplayTag / FGameplayTagContainer UPROPERTYs, then (2) reflection
	 * sweep over each component, then (3) for USimpleCoreObserverComponent subclasses, the virtual ApplyTagRenames adds any
	 * specialty handling (Observer's TMap-with-FGameplayTag-keys is the canonical specialty case). Returns the number
	 * of actors modified.
	 */
	static int32 ApplyTagRenamesToLoadedWorlds(const TMap<FName, FName>& Renames);

	/**
	 * Writes tag rename pairs as +GameplayTagRedirects entries on UGameplayTagsSettings and persists the section to the project's
	 * Config/DefaultGameplayTags.ini. Returns the count of NEW redirect entries added (entries whose OldTagName already maps to
	 * something in the CDO are skipped; UE's redirect resolver walks the map transitively at lookup time, so a stale chain like
	 * A->B already resolves to the eventual canonical without a second A->C entry).
	 *
	 * UE's deserialization-time redirect mechanism heals FGameplayTag UPROPERTY fields automatically once a redirect is registered -
	 * component fields, TMap keys, TArray entries, FGameplayTagContainer contents, FInstancedStruct interiors. The K2-node pin
	 * DefaultValue case is NOT covered here (pin defaults are stored as strings, not FGameplayTag structs); that gap is handled by
	 * ApplyTagRenamesToBlueprintGraphs.
	 *
	 * Callers are responsible for triggering UGameplayTagsManager::EditorRefreshGameplayTagTree once per compile action after all
	 * renames are written to rebuild the redirect map for subsequent FGameplayTag deserialization.
	 */
	static int32 WriteGameplayTagRedirects(const TMap<FName, FName>& Renames);

	/** True when the redirects are available on disk, including when they were already present. */
	static TSharedPtr<FQuestTagRedirectTransaction> RecordTagRedirectTransaction(UObject& Owner);
	static bool TryWriteGameplayTagRedirects(const TMap<FName, FName>& Renames, int32& OutAdded,
		const TSharedPtr<FQuestTagRedirectTransaction>& Transaction = nullptr);
	/** Rejects duplicate destination keys in any authored observer subscription map before publication. */
	static bool FindObserverTagRenameConflict(const TMap<FName, FName>& Renames, FString& OutError);
	static bool IsTagRedirectTransactionActive(const TSharedPtr<FQuestTagRedirectTransaction>& Transaction);
	static void PlanPendingTagRenames(const TMap<FName, FName>& Renames, const TSharedPtr<FQuestTagRedirectTransaction>& Transaction);
	static void RememberLoadedTagReferenceAsset(UObject* Asset);
	static int32 ApplyPublishedTagRenames(const TMap<FName, FName>& Renames,
		const TSharedPtr<FQuestTagRedirectTransaction>& Owner, bool bDeferred);
	static void PreserveTagReferenceRevision(UObject* Asset, class FObjectPreSaveContext Context);
	static void ConfirmTagReferenceRevisionSaved(FName PackageName);
	static void ReconcileTagReferencesAfterUndo();
	static bool HasPendingTagRedirectUndo();
	static bool FlushPendingTagRedirectUndo();
	
	/**
	 * Remove redirect entries by OldTagName, preserving every other line in the file verbatim. The inverse of
	 * WriteGameplayTagRedirects and deliberately beside it: the file path, section header, line prefix and quoted-value
	 * conventions are shared, and a second parser of the same format would be one drift away from disagreeing with the
	 * writer about what a redirect line is.
	 *
	 * THE CALLER OWNS THE DECISION. This performs no analysis - it removes what it is told to, on the caller's proof
	 * that those redirects are spent. Deleting a live redirect silently un-heals every asset still holding its old
	 * name, so nothing here should be invoked on a guess.
	 *
	 * @return how many redirect lines were removed.
	 */
	static int32 RemoveGameplayTagRedirects(const TSet<FName>& OldTagNames);
	
	/**
	 * Walks every loaded UBlueprint's generated-class CDO and rewrites any FGameplayTag or FGameplayTagContainer field whose stored
	 * tag name appears as an OldTagName in Renames. Required because UE's GameplayTagRedirects heals values at deserialization time -
	 * an already-loaded CDO retains its old value in memory until the class is reloaded. Variables that aren't Instance Editable are
	 * read directly from the CDO at runtime, so they wouldn't pick up the rename otherwise without an editor restart.
	 *
	 * Covers top-level FGameplayTag UPROPERTYs and FGameplayTagContainer UPROPERTYs on the CDO. Does not currently descend into nested
	 * USTRUCTs, FInstancedStruct interiors, or TMap / TArray element types other than FGameplayTag - those fields heal naturally on
	 * next BP load via UE's deserialization redirect.
	 *
	 * Authored observer maps on native default components, SCS templates and inherited overrides are rekeyed through
	 * the component's API. Returns the number of modified Blueprint assets.
	 */
	static int32 ApplyTagRenamesToLoadedBlueprintCDOs(const TMap<FName, FName>& Renames);
	
	/**
	 * Walks every loaded asset (excluding UBlueprint and UWorld, which are handled by sibling helpers) and applies the
	 * rename map to any matching FGameplayTag / FGameplayTagContainer UPROPERTYs on the asset object itself. Covers
	 * UDataAsset, UDataTable, and adopter custom asset types - anything loaded in memory that holds tag UPROPERTYs and
	 * isn't already covered by the actor + BP CDO sweeps. Marks each modified asset dirty so Save All persists the
	 * healed values to disk. Returns the number of assets modified.
	 */
	static int32 ApplyTagRenamesToLoadedAssets(const TMap<FName, FName>& Renames);
	
	/**
	 * Walks the node's Outer chain (through any Quest container graphs) to the owning UQuestlineGraph asset, then
	 * matches the node's QuestGuid against CompiledNodes to resolve its compiled runtime tag. Works for any
	 * UQuestlineNode_ContentBase descendant (Quest, Step, LinkedQuestline). Returns an invalid tag when the node
	 * hasn't been compiled yet or the graph Outer chain is broken.
	 */
	static FGameplayTag FindCompiledTagForNode(const UQuestlineNode_ContentBase* ContentNode);

	/**
	 * Compiler-adjacent resolver - returns the WorldState fact tag a prereq-expression leaf reading OutputPin would check
	 * at runtime, plus the source node's compiled runtime tag (OutSourceTag). Mirrors the content-node branches of
	 * FQuestlineGraphCompiler::CompilePrerequisiteFromOutputPin: AnyOutcomeOut resolves to QuestState.<src>.Completed;
	 * NamedOutcomeOut resolves to QuestState.<src>.Path.<leaf>. Returns invalid tags for pin roles the examiner treats
	 * as drill-through (Rule Entry Forward) or RuleRef (Rule Exit); those code paths don't flatten to leaves in the
	 * examiner tree. Used by the Prereq Examiner for PIE leaf coloring.
	 */
	static FGameplayTag ResolveLeafFactForOutputPin(const UEdGraphPin* OutputPin, FGameplayTag& OutSourceTag);
	
	/**
	 * Returns true if the content node's reconstructed tag (from current labels) matches its last compiled tag. False when
	 * renamed since last compile, never compiled, or the Outer chain is broken. Works for any UQuestlineNode_ContentBase
	 * descendant - widgets displaying a "Recompile to update tags" warning use this as the source of truth.
	 */
	static bool IsContentNodeTagCurrent(const UQuestlineNode_ContentBase* ContentNode);

	/** Back-compat thin wrapper - prefer IsContentNodeTagCurrent. Same semantics, Step-typed argument. */
	static bool IsStepTagCurrent(const UQuestlineNode_Step* StepNode);

	/**
	 * Syncs a node's pins of a given category to match a desired set of pin names. Pins not in DesiredPinNames are orphaned
	 * (if wired) or removed (if unwired). Missing names are created. After the add/remove pass, pins of the category are
	 * reordered in the node's Pins array so their positions match DesiredPinNames order - this means toggle-off-then-on returns
	 * a pin to its original position rather than the bottom of the category. Orphaned pins (present but not in DesiredPinNames)
	 * are placed after desired pins, preserving their relative order. Calls Modify() and NotifyGraphChanged() internally.
	 *
	 * Callers control ordering by the order of DesiredPinNames - sort alphabetically for stable display, leave in index order
	 * for ordinal-named pins (e.g., "Condition_0", "Condition_1", ...).
	 */
	static void SyncPinsByCategory(UEdGraphNode* Node,	EEdGraphPinDirection Direction, FName PinCategory, const TArray<FName>& DesiredPinNames, const TSet<FName>& InsertBeforeCategories = {});

	/**
	 * In-place alphabetical sort for pin-name arrays passed to SyncPinsByCategory. Use when the pin category should display
	 * in stable alphabetical order regardless of the source-data traversal order that produced the array (e.g., outcome pins
	 * derived from objective UPROPERTY order, Exit tag collection order, or IncomingSignals array order).
	 */
	static void SortPinNamesAlphabetical(TArray<FName>& PinNames);
	
	/**
	 * Scans all UQuestlineGraph assets in the project (AR scan + sync load) for ActivationGroup setters and getters that
	 * CONNECT to InGroupTag, and builds a full topology: for each setter, content-node sources feeding its Activate input;
	 * for each getter, content-node destinations reached by its Forward output. Walkers delegate to the existing
	 * CollectEffectiveSources / CollectActivationTerminals primitives. Intended for authoring-time inspection widgets;
	 * sync-loading is accepted overhead for on-select invocation.
	 *
	 * Matching follows the bus rather than tag equality, because a subscription receives its own channel and every
	 * descendant of it: a setter qualifies if it publishes on InGroupTag or any DESCENDANT, and a getter qualifies if it
	 * subscribes on InGroupTag or any ANCESTOR. Each endpoint carries its own EndpointTag and an EGroupEndpointMatch
	 * saying which case it is, so callers can distinguish "on this tag" from "reaches this tag".
	 */
	static void CollectActivationGroupTopology(const FGameplayTag& InGroupTag, FGroupExaminerTopology& OutTopology);

	/**
	 * Builds a prerequisite expression tree for SPrereqExaminerPanel, dispatched by ContextNode's type. Handles four
	 * entry points:
	 *   Content node (Quest / Step / LinkedQuestline / Outcome terminal) - walks the node's Prerequisites input pin.
	 *   Combinator (AND / OR / NOT) - emits the combinator as the root, walks each condition input.
	 *   Rule Entry - walks the Entry's Enter input; tree's RuleTag + RuleEntryNode populated for the header.
	 *   Rule Exit - resolves the Exit's tag to its defining Entry (local graph first, cross-asset AR fallback), walks that
	 *     Entry's Enter input; tree's RuleTag + RuleEntryNode populated.
	 * Knots are traversed transparently. Rule Exit references encountered during the walk emit RuleRef nodes with the
	 * referenced Entry's Enter expression eagerly attached as children (cycle-guarded against mutually referenced rules).
	 * Rule Entry Forward pins are inlined directly (direct-eval - no RuleRef boundary). Returns a tree with
	 * RootIndex == INDEX_NONE when the context has no wired expression.
	 */
	static FPrereqExaminerTree CollectPrereqExpressionTopology(UEdGraphNode* ContextNode);

	/**
	 * Project-wide prerequisite reference validator. Scans every UQuestlineGraph asset and emits diagnostics for:
	 *   Error   - prereq leaves whose resolved fact tag isn't in the union of all compiled-tag sets.
	 *   Error   - Rule Exits whose referenced GroupTag isn't in the compiled-tag universe.
	 *   Warning - Rule Entries whose GroupTag isn't referenced by any Rule Exit in the project.
	 * Sync-loads assets (explicit designer action; matches Compile All's cost model). Read-only. Each diagnostic
	 * carries an FActionToken that navigates to the offending node on click.
	 */
	static FQuestTagValidationResult ValidateProjectPrereqTags();

	/**
	 * Collects one FStaleQuestTagEntry per designer-authored tag on a UQuestGiverComponent / UQuestTriggerComponent /
	 * UQuestObserverComponent that fails IsTagRegisteredInRuntime, across the surfaces Scope turns on: loaded editor
	 * worlds, actor Blueprint CDOs, and unloaded levels. An empty tag is unset, not stale, and is skipped the way the
	 * runtime skips it. Pass OutCoverage to learn what failed to load and so was never looked at - a caller that turns
	 * the result into a pass/fail verdict has to check it.
	 */
	static TArray<FStaleQuestTagEntry> CollectStaleQuestTagEntries(FStaleTagScanScope Scope = FStaleTagScanScope(),	FStaleTagScanCoverage* OutCoverage = nullptr);

	/**
	 * Single-actor stale-tag scan. Walks the actor's components, dispatches by component type, and emits one
	 * FStaleQuestTagEntry per stale tag found. Useful for targeted recovery flows (e.g. the panel's PostUndo
	 * handler, which only needs to re-derive entries for the specific actor whose tags an undo just restored,
	 * rather than re-walking the entire project). Source + PackagePath are stamped on every emitted entry.
	 */
	static void ScanActorForStaleTags(AActor* Actor, EStaleQuestTagSource Source, const FString& PackagePath, TArray<FStaleQuestTagEntry>& OutEntries);
	
	/**
	 * Appends an "Examine Prerequisite Expression" entry to a right-click context menu section. Resolves the owning editor
	 * via GetEditorForNode and calls PinPrereqExaminer.
	 */
	static void AddExaminePrereqExpressionEntry(FToolMenuSection& Section, UEdGraphNode* ContextNode);
	
	/**
	 * Opens the node's containing UQuestlineGraph asset in the Graph Editor and focuses the node. No-op if the node has no
	 * resolvable UQuestlineGraph outer or if GEditor is unavailable. Extracted from the compiler's AddNodeNavigationToken
	 * inner lambda so live UI (detail-panel hyperlinks, future examiner widgets) can share a single navigation entry point.
	 */
	static void NavigateToEdGraphNode(const UEdGraphNode* Node);

	/**
	 * Returns the FQuestlineGraphEditor toolkit instance currently editing the node's containing UQuestlineGraph, or nullptr
	 * if no editor is open for that asset. Walks the node's outer chain to locate the containing graph, then queries
	 * UAssetEditorSubsystem. Used by UI actions that need to dispatch to the editor (e.g. Group Examiner context-menu pinning).
	 */
	static FQuestlineGraphEditor* GetEditorForNode(const UEdGraphNode* Node);

	/**
	 * Appends an "Examine Group Connections" menu entry that pins the given node's GroupTag in the Group Examiner panel.
	 * Extracted to utilities because the action is identical for activation setter and getter nodes. Action is disabled when
	 * the GroupTag is invalid. Node captured as TWeakObjectPtr so stale references after GC no-op cleanly.
	 */
	static void AddExamineGroupConnectionsEntry(FToolMenuSection& Section, UEdGraphNode* Node, FGameplayTag GroupTag);
	
private:
	/** Walks the graph outer chain from any content node to reconstruct its compiled tag. */
	static FGameplayTag ReconstructNodeTagInternal(const UQuestlineNode_ContentBase* ContentNode);

	/**
	 * Shared contextual-query body. Walks the Asset Registry for non-home questline packages, suffix-matches on the node's
	 * relative path, and invokes TagToActorNames() per contextual tag to resolve the actor list. Both
	 * FindContextualGiversForNode and FindContextualObserversForNode are thin wrappers around this. LogLabel is emitted in
	 * the Verbose diagnostic line for trace clarity.
	 */
	static TArray<FQuestContextualActor> CollectContextualActorEntries(const UQuestlineNode_ContentBase* ContentNode,
		TFunctionRef<TArray<FString>(const FGameplayTag&)> TagToActorNames, const TCHAR* LogLabel);
};

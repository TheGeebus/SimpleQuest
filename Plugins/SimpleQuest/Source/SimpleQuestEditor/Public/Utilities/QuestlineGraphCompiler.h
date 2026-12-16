// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Logging/TokenizedMessage.h"
#include "Quests/Types/PrerequisiteExpression.h"


enum class EResettableReplay : uint8;

struct FQuestGraphResolution;
struct FQuestBoundaryCompletion;
struct FIncomingSignalPinSpec;
struct FQuestEntryRouteList;

class UQuestlineGraph;
class UQuestlineNode_ContentBase;
class UQuestlineNode_UtilityBase;
class UQuestNodeBase;
class UQuestRewardBase;
class URewardSetDataAsset;
class UQuest;
class UEdGraphPin;
class FQuestlineGraphTraversalPolicy;


/**
 * Compiles a UQuestlineGraph asset, walking the graph structure and writing derived data to each quest/step CDO.
 *
 * A single recursive CompileGraph call (do not call directly, prefer Compile) handles all linked Quest and Step node
 * objects. LinkedQuestline graph nodes compile to UQuest runtime instances under a nested tag namespace
 * (SimpleQuest.Questline.<ParentID>.<NodeLabel>.<InnerNode>) - the linked asset's content is inlined as the UQuest's inner
 * routing but the LinkedQuestline itself retains a first-class compiled tag, lifecycle events, and save identity.
 *
 * - Call Compile as the entry point to both validate the questline graph asset and initiate recursive compilation.
 *
 * Use ISimpleQuestEditorModule::RegisterCompilerFactory to provide a custom subclass.
 * @see ISimpleQuestEditorModule::RegisterCompilerFactory
 */
class SIMPLEQUESTEDITOR_API FQuestlineGraphCompiler
{
public:
	/**
	 * Flatten referenced reward sets into Out, in listed order, ahead of whatever inline rewards the caller appends
	 * after. Shared by the two authoring surfaces that can reference a set - a Grant Rewards node and a questline's
	 * per-outcome rewards - so a fix to one cannot drift from the other.
	 *
	 * Names each duplicate "<NamePrefix>_<set>_<reward>". The two indices are both load-bearing: the outer object is
	 * shared, and a name colliding with an inline reward's is a hard crash whenever their classes differ.
	 * ContextLabel names the owner in a diagnostic; DiagnosticNode is optional and makes the log entry clickable.
	 */
	void FlattenRewardSets(
		const TArray<TSoftObjectPtr<URewardSetDataAsset>>& Sets,
		UObject* Outer,
		const FString& NamePrefix,
		const FString& ContextLabel,
		const UEdGraphNode* DiagnosticNode,
		TArray<TObjectPtr<UQuestRewardBase>>& Out,
		const UObject* DiagnosticAsset = nullptr);

	/**
	 * Reports rewards still pointing at the deprecated Quest Loot Table data asset. Call once the reward array is
	 * COMPLETE - after the inline rewards, not merely after FlattenRewardSets - because a legacy reference is far more
	 * likely on an authored reward than inside a shared set. ContextLabel names the owner in the diagnostic;
	 * DiagnosticNode is optional and makes the entry clickable.
	 */
	void WarnOnDeprecatedRewards(const TArray<TObjectPtr<UQuestRewardBase>>& Rewards, const FString& ContextLabel, const UEdGraphNode* DiagnosticNode, const UObject* DiagnosticAsset = nullptr);

	void HarvestQuestlineRewards(const UQuestlineGraph* SourceGraph, UQuestlineGraph* OwnerGraph, FName IdentityName);
	FQuestlineGraphCompiler();
	virtual ~FQuestlineGraphCompiler();

    /**
     * Entry point. Validates the asset, then kicks off recursive graph compilation. Collects and registers all nested and
     * linked quest Gameplay Tags. Replaces the asset's compiled model only on success.
     */
	virtual bool Compile(UQuestlineGraph* InGraph);

	/** Run normal diagnostics on a transient reconstruction without claiming the author's identity. */
	bool CompileForVerification(UQuestlineGraph& Copy, const UQuestlineGraph& Author);
	bool VerifiedByNameOnly() const { return bVerifiedByNameOnly; }

protected:
	/**
	 * Compiles one graph level. Assigns QuestContentGuid and ContextualTag to all content node CDOs, then resolves output pin
	 * wiring into NextNodesOnSuccess / NextNodesOnFailure. Recurses into linked questline graph assets.
	 *
	 * @param Graph							The questline graph asset to compile.
	 * @param TagPrefix						Sanitized questline ID used as the tag namespace for this graph's nodes.
	 * @param AssetScopedAliasPrefixes		
 	 * @param BoundaryCompletionsByPath		Inherited boundary completions keyed by Exit OutcomeTag (NAME_None for Any-Outcome catch-all).
	 *										Mirrors BoundaryTagsByPath: consumed by ResolvePinToTags when crossing an Exit.
	 * @param VisitedAssetPaths				Stack of asset paths currently open in the recursion, used for cycle detection.
	 * @param OutEntryTagsByPath			Tags from input pins connected to optional Outcome graph entry pins on Quest or Linked
	 *										Questline child graphs
	 * @param bIncomingResettable			
	 * @return								Returns the tags connected to an Any Outcome graph entry pin
	 */
	virtual TArray<FName> CompileGraph(
		UEdGraph* Graph,
		const FString& TagPrefix,
		const TArray<FString>& AssetScopedAliasPrefixes,
		const TMap<FName, TArray<FQuestBoundaryCompletion>>& BoundaryCompletionsByPath,
		TArray<FString>& VisitedAssetPaths,
		TMap<FName, FQuestEntryRouteList>* OutEntryTagsByPath = nullptr,
		bool bIncomingResettable = false);	

	/**
	 * Follows an output pin through knots, exit nodes, and linked questline nodes, collecting the gameplay tags of all terminal
	 * content nodes. Exit nodes return the appropriate boundary tag set. LinkedQuestline nodes are compiled recursively and
	 * their entry tags are returned in their place.
	 *
	 * @param FromPin						The output pin to trace.
	 * @param TagPrefix						Tag namespace of the currently compiling graph. Used to resolve the linked node's own downstream
	 *										connections before recursing into the linked asset.
     * @param BoundaryCompletionsByPath	    Inherited boundary completions for this compile context, keyed by Exit OutcomeTag. Looked up by
	 *										the Exit-crossing branch of the walk and accumulated into OutBoundaryCompletions.
	 * @param VisitedAssetPaths				Cycle detection stack, shared with CompileGraph.
	 * @param OutTags						Accumulates the resolved tags.
	 * @param OutBoundaryCompletions		Out-accumulator for boundary completions picked up as the walk crosses Exits. Caller appends
	 *										these to the corresponding routing table so ChainToNextNodes can fire them at runtime.
	 * @param OutVisitedExitsByPath			Outcome deduplication detection stack.
	 * @param OutResolvedGraphs				Accumulator for graph resolutions as the walk encounters Outcome nodes. Gathers every declared
	 *										outcome tag from a graph paired with that asset's root ID tag.
	 * @param OutDeactivateTags				Accumulates destinations reached on a Deactivate input rather than an Activate one - an outcome
	 *										pin wired to a Deactivate pin, meaning "when this resolves, stop that node." Kept separate from
	 *										OutTags because the two compile into different routing sets: NextNodesByPath activates, and
	 *										NextNodesToDeactivateByPath stops. Null when the caller routes no deactivations, in which case
	 *										those destinations are skipped exactly as they were before the split existed.
	 */
	virtual void ResolvePinToTags(
		UEdGraphPin* FromPin,
		const FString& TagPrefix,
		const TMap<FName, TArray<FQuestBoundaryCompletion>>& BoundaryCompletionsByPath,
		TArray<FString>& VisitedAssetPaths,
		TArray<FName>& OutTags,
		TArray<FQuestBoundaryCompletion>& OutBoundaryCompletions,
		TMap<FName, TArray<TWeakObjectPtr<const UEdGraphNode>>>* OutVisitedExitsByPath = nullptr,
		TArray<FQuestGraphResolution>* OutResolvedGraphs = nullptr,
		TArray<FName>* OutDeactivateTags = nullptr);
	
	/**
	 * Sanitizes a designer-entered node label into a valid Gameplay Tag segment. Replaces spaces and invalid characters with
	 * underscores, removes leading/trailing whitespace. May be overriden to change the default behavior, which is to simply
	 * call SimpleQuestEditorUtilities::SanitizeQuestlineTagSegment.
	 */
	virtual FString SanitizeTagSegment(const FString& InLabel) const;
	
	/**
     * Entry point for prerequisite expression compilation. Called from Pass 2 for each content node with something wired to its
     * Prerequisites pin. Returns a trivially-true expression if the pin is empty.
     */
    virtual FPrerequisiteExpression CompilePrerequisiteExpression(UEdGraphPin* PrerequisiteInputPin, const FString& TagPrefix, TArray<FString>& VisitedAssetPaths);
	
	/** Constructs the FName used to register and look up a node's gameplay tag. */
	virtual FName MakeNodeTagName(const FString& TagPrefix, const FString& SanitizedLabel) const;

	/**
	 * Rules for moving between nodes. Subclass and register via ISimpleQuestEditorModule interface to override classification logic.
	 * 
	 * For creating new node types, prefer to subclass UQuestlineNodeBase and override internal classification methods such as IsExitNode, etc.
	 */
	TUniquePtr<FQuestlineGraphTraversalPolicy> TraversalPolicy;
	
	virtual void RegisterCompiledTags(UQuestlineGraph* InGraph);

	bool bVerifiedByNameOnly = false;
	FGameplayTag BindCompiledName(FName Name, bool bRequired = true);
	void ResolvePrerequisiteTags(const UQuestlineGraph& Graph);
	
private:
	/**
	 * The recursion behind FlattenRewardSets. OnPath is the stack of sets currently being expanded - deliberately a
	 * PATH rather than a visited set, because a base bundle included by two different chapter sets is legitimate and
	 * should be granted twice, while a set reachable from itself never terminates. A visited set would conflate the
	 * two and silently drop the second legitimate inclusion.
	 */
	void FlattenRewardSetsInternal(
		const TArray<TSoftObjectPtr<URewardSetDataAsset>>& Sets,
		UObject* Outer,
		const FString& NamePrefix,
		const FString& ContextLabel,
		const UEdGraphNode* DiagnosticNode,
		TArray<const URewardSetDataAsset*>& OnPath,
		TArray<TObjectPtr<UQuestRewardBase>>& Out, const UObject* DiagnosticAsset = nullptr);

	/**
	 * Step / inner-container compiled tag → its IMMEDIATE containing UQuest's compiled tag. Populated during
	 * CompileNodeRegistration as instances are registered, while CurrentInnerContainerTag tracks the wrapper
	 * whose inner graph is currently being compiled. Cleared at Compile() start. Read by ComputeContainerReachability
	 * to walk ancestor chains and to filter routing-walk traversal by structural containment.
	 */
	TMap<FName, FName> ImmediateContainerByTag;

	/**
	 * Tracks the wrapper UQuest whose inner graph is currently being compiled. NAME_None at root level.
	 * Save/restored across recursive CompileGraph calls in CompileNodeRegistration's wrapper branches so each
	 * inner registration sees its direct container. Cleared at Compile() start.
	 */
	FName CurrentInnerContainerTag = NAME_None;
	
	/**
	 * The questline asset whose root scope is being compiled at the current recursion depth. Set at the top of
	 * Compile() to the root asset's identity tag, and save/restore-guarded around each LinkedQuestline inner
	 * CompileGraph recursion to the linked asset's identity. Unchanged across Quest container inner-graph
	 * recursion (containers don't change the asset). Read by the Exit-visit branch of ResolvePinToTags to
	 * attribute root-scope Exit reaches to the right asset for graph-resolution publishing.
	 */
	FName CurrentAssetIdentityName;

	struct FNamedGraphResolution
	{
		FName Identity;
		FGameplayTag Outcome;
		FName PlacementTagName;
		bool operator==(const FNamedGraphResolution&) const = default;
	};

	struct FGraphExitRoutes
	{
		TArray<FNamedGraphResolution> AnyOutcome;
		TArray<FNamedGraphResolution> Forward;
		TMap<FName, TArray<FNamedGraphResolution>> ByPath;
	};

	TMap<FName, FGraphExitRoutes> GraphExitRoutes;
	TMap<FString, TArray<FName>> EntryDeactivationsByScope;
	TMap<UQuest*, FName> LinkedAssetIdentities;
	const UQuestlineGraph* VerificationCopy = nullptr;
	TSet<FName> PlannedNames;
	const UQuestlineGraph* VerificationAuthor = nullptr;
	TMap<FName, FSoftObjectPath> CompileIdentityOwners;
	bool ValidateIdentityOwner(const UQuestlineGraph& Source, const FString& Prefix, const UEdGraphNode* Placement = nullptr);

	TArray<FNamedGraphResolution> ResolveCompilePin(
		UEdGraphPin* Pin, const FString& TagPrefix,
		const TMap<FName, TArray<FQuestBoundaryCompletion>>& BoundaryCompletionsByPath,
		TArray<FString>& VisitedAssetPaths,
		TArray<FName>& OutTags, TArray<FQuestBoundaryCompletion>& OutBoundaries,
		TMap<FName, TArray<TWeakObjectPtr<const UEdGraphNode>>>* OutVisitedExits,
		TArray<FName>& OutDeactivations);
	bool MaterializeGraphIdentities(UQuestlineGraph& Pending, bool bMaterialize);

	/**
	 * Per-compile accumulators for ActivationGroup signal-side dependencies. Populated during CompileNode-
	 * Registration's setter / listener walks; stamped onto UQuestlineGraph::OutwardSetterGroupTags + Listener-
	 * GroupTags at the end of Compile(). Drives the manager's reachability-walked async-load: when a graph
	 * registers, the manager walks the graph's outward setter tags, finds any other graph with a listener on
	 * the same tag, and async-loads it. Replaces the broader "auto-load all listener-bearing graphs at
	 * startup" pattern with reachability-driven lazy loading.
	 */
	TSet<FGameplayTag> CompiledSetterGroupTags;
	TSet<FGameplayTag> CompiledListenerGroupTags;
	
	/**
	 * Post-compile pass - populates UQuest::InnerStepTags + UQuest::ReachableStepsByActivatePin and
	 * UQuestStep::AncestorContainerTags. Called from Compile() after RegisterCompiledTags so FGameplayTag
	 * resolution succeeds.
	 */
	void ComputeContainerReachability(UQuestlineGraph* InGraph);

	/**
	 * Resolves each completing node's per-path reward advertisement (ReachableRewardsByPath). Runs AFTER the routing
	 * tables (NextNodesByPath / NextNodesOnForward / NextNodesOnAnyOutcome) are populated: it walks a node's completion
	 * routes to the reward nodes downstream, following reward + pass-through util forward chains and stopping at the
	 * next content node (whose rewards belong to it). Steps AND containers advertise.
	 */
	static void BuildRewardManifest(UQuestlineGraph* InGraph);

	/**
	 * Refuses a node that reaches the same questline end node from BOTH a named outcome pin and its Any Outcome pin.
	 * Any Outcome fires on every completion, so the pair overlaps and the questline resolves TWICE for one completion.
	 *
	 * The graph schema already refuses to DRAW this, but the schema is editor-only and the resolver's apply path links
	 * pins raw (QuestInPlaceApply's AddedEdges loop calls MakeLinkTo without consulting CanCreateConnection), so an
	 * imported bundle can author what the editor forbids. Compiled data is what the runtime consumes, which makes this
	 * the one checkpoint every authoring route has to pass.
	 */
	void RefuseOverlappingExitAttribution(UQuestlineGraph* InGraph);

	/**
	 * Parallel-path warning data structures. Populated during the compile pass, analyzed at the end of Compile(). All keyed
	 * by compiled tag names (FName) so LinkedQuestline boundary crossings work via the same compiled-tag naming the rest of
	 * the compiler uses. Cleared at Compile() start.
	 */
	struct FSourcePathKey
	{
		FName SourceTag;	// compiled tag of the source content node
		FName Path;			// path identity (outcome tag's full FName for static placements; sanitized PathName for dynamic
							// placements). NAME_None = "any path from this source".

		bool operator==(const FSourcePathKey& Other) const
		{
			return SourceTag == Other.SourceTag && Path == Other.Path;
		}
		friend uint32 GetTypeHash(const FSourcePathKey& Key)
		{
			return HashCombine(GetTypeHash(Key.SourceTag), GetTypeHash(Key.Path));
		}
	};
	
	/**
	 * Given a spec's (SourceNodeGuid, ParentAsset), resolves the compiled ContextualTag of the source content node. Used as the
	 * SourceFilter on entry destinations so runtime routing can discriminate per-source. Returns NAME_None when the source
	 * cannot be located (unresolvable asset, missing node, etc.) - caller emits a warning and skips the spec.
	 */
	TMap<const UQuestlineGraph*, FString> ActivePlacementPrefixes;
	FName ResolveSourceFilterTag(const FIncomingSignalPinSpec& Spec, const UQuestlineGraph* ChildAsset) const;

	/**
	 * Recursively collects content-node (source, outcome) pairs that transitively reach a graph's boundary via any combination
	 * of direct wires, Entered-pin passthroughs, and Entry-spec-pin passthroughs. Extends the one-level `CollectEntryReachingSources`
	 * by continuing the walk up through Entry indirections until a concrete content-node source is found or the walk escapes
	 * the compile tree (filtered by VisitedAssetPaths). Cycle-guarded via VisitedGraphs - a graph visited once doesn't re-emit.
	 */
	void CollectTransitiveParentSources(UEdGraph* InGraph, const TArray<FString>& VisitedAssetPaths, TSet<FSourcePathKey>& OutKeys, TSet<UEdGraph*>& VisitedGraphs);
	
	/**
	 * Walks the Outer chain from a content node up to its containing asset, collecting sanitized ancestor labels, then composes
	 * the compiled ContextualTag: SimpleQuest.Questline.<QuestlineID>.<AncestorLabel>...<NodeLabel>. Independent of compile pass
	 * ordering - uses editor-time data only.
	 */
	FName ComputeCompiledTagForContentNode(const UQuestlineNode_ContentBase* SourceNode, const UQuestlineGraph* ContainingAsset) const;

	/** Logs a compile error and sets the internal error flag. */
	void AddError(const FString& Message, const UEdGraphNode* Node = nullptr);

	/**
	 * Asset is the fallback target when there is no node to point at - questline-level rewards belong to the graph
	 * asset rather than to any node, and a diagnostic with nothing clickable is one a designer has to hunt for.
	 */
	void AddWarning(const FString& Message, const UEdGraphNode* Node = nullptr, const UObject* Asset = nullptr);

	/** Internal questline compiler error flag. Returned by the main Compile function. */
	bool bHasErrors = false;

	/** FMessageLog error logging messages accumulated during compilation */	
	TArray<TSharedRef<FTokenizedMessage>> Messages;
	int32 NumErrors = 0;
	int32 NumWarnings = 0;
	
	/**
	 * Accumulates all compiled node classes across the full recursive compilation run. This is the runtime data set, which inlines
	 * linked questline graph nodes, effectively erasing them. Written to the top-level graph by Compile().
	 */
	TMap<FName, TObjectPtr<UQuestNodeBase>> AllCompiledNodes;

	/**
	 * Accumulates all compiled node classes across the full recursive compilation run. Includes linked graph nodes, which are
	 * inlined in the runtime data set. This set is used for in-editor navigation. Written to the top-level graph by Compile().
	 */
	TMap<FName, TObjectPtr<UEdGraphNode>> AllCompiledEditorNodes;
	
	/** Accumulates all compiled quest tags across the full recursive compilation run. Written to the top-level graph by Compile(). */
	TArray<FName> AllCompiledQuestTags;	

	/**
	 * Per-node asset-scoped alias FName lists, keyed by ContextualTag's FName. Populated during CompileNodeRegistration
	 * as each node materializes; consumed by ComputeContainerReachability's post-pass to call ResolveAssetScopedAliasTags
	 * on each instance once the runtime tag manager has the alias FNames registered. Empty entry for nodes with no
	 * LinkedQuestline ancestors (top-level content of the compile asset).
	 */
	TMap<FName, TArray<FName>> CompiledAliasFNamesByContextualTag;
	
	static FName MakeUtilityKey(const UEdGraphNode& Node, const FString& TagPrefix, EFindName FindType = FNAME_Add);
	FName FindCompiledUtilityKey(const UEdGraphNode& Node, const FString& TagPrefix) const;
	
	/** Renames detected during the most recent Compile(), keyed as FName (old → new). */
	TMap<FName, FName> DetectedTagRenames;

	/**
	 * Recursive helper. Walks one output pin in the prerequisite expression sub-graph and appends the corresponding node(s) to 
	 * OutExpression. Returns the index of the root node added, or INDEX_NONE if the pin could not be resolved.
	 */
	int32 CompilePrerequisiteFromOutputPin(
		UEdGraphPin* OutputPin,
		const FString& TagPrefix,
		TArray<FString>& VisitedAssetPaths,
		TSet<const UEdGraphNode*>& OnPath,
		FPrerequisiteExpression& OutExpression);

	/**
	 * Follows the Deactivated output pin and splits resolved node tags by destination pin category: connections to Activate inputs
	 * populate OutActivateTags (NextNodesOnDeactivation); connections to Deactivate inputs populate OutDeactivateTags
	 * (NextNodesToDeactivateOnDeactivation).
	 */
	void ResolveDeactivatedPinToTags(
		UEdGraphPin* FromPin,
		const FString& TagPrefix,
		TArray<FString>& VisitedAssetPaths,
		TArray<FName>& OutActivateTags,
		TArray<FName>& OutDeactivateTags);

	/**
	 * Resolves an inner graph's Entry-node Deactivated pin into the two routing sets a boundary instance carries.
	 * Shared by the inline-Quest and LinkedQuestline paths - both wrap an inner graph whose Entry node describes what
	 * happens when that boundary deactivates.
	 */
	void MergeEntryDeactivatedRouting(
		const UEdGraph* InnerGraph,
		const FString& InnerPrefix,
		TArray<FString>& VisitedAssetPaths,
		TArray<FName>& OutActivateTags,
		TArray<FName>& OutDeactivateTags);

	/**
	 * Emits a tokenized compile-time warning when a single content-node output pin reaches two or more distinct Outcome
	 * terminals sharing the same OutcomeTag. The compiler accepts the union of reached destinations, but the authoring
	 * is ambiguous - one outcome should route through one terminal. Called from the outcome-routing pass after
	 * ResolvePinToTags returns the visited-exits collection.
	 */
	void EmitDuplicateOutcomeRoutingWarning(
		const UEdGraphNode* SourceNode,
		const UEdGraphPin* SourcePin,
		const FName& DuplicatedPathIdentity,
		const TArray<TWeakObjectPtr<const UEdGraphNode>>& DuplicateExits,
		const FString& TagPrefix);
	
	/** Appends a clickable action token that navigates to the given node in the graph editor. */
	void AddNodeNavigationToken(TSharedRef<FTokenizedMessage>& Msg, const UEdGraphNode* Node);
	/** Appends a clickable action token that navigates to the given editor asset. */
	void AddAssetNavigationToken(TSharedRef<FTokenizedMessage>& Msg, const UObject* Asset);

	/** Pass 1: iterate content nodes, validate labels, create runtime instances, assign tags. */
	void CompileNodeRegistration(
		UEdGraph* Graph,
		const FString& TagPrefix,
		const TArray<FString>& AssetScopedAliasPrefixes,
		const TMap<FName, TArray<FQuestBoundaryCompletion>>& BoundaryCompletionsByPath,
		TArray<FString>& VisitedAssetPaths,
		TArray<UQuestlineNode_ContentBase*>& OutContentNodes,
		TMap<UQuestlineNode_ContentBase*, UQuestNodeBase*>& OutNodeInstanceMap,
		bool bIncomingResettable);

	/** Pass 1b: compile all group nodes - prereq setters (merged), activation setters, activation getters. */
	void CompileGroupSetters(
		UEdGraph* Graph,
		const FString& TagPrefix,
		TArray<FString>& VisitedAssetPaths);

	/**
	 * Pass 1c: create runtime instances for utility nodes (SetBlocked, ClearBlocked, StartQuestline, PrereqGate, ...).
	 * VisitedAssetPaths is forwarded to CompilePrerequisiteExpression for utility nodes that expose a Prerequisites
	 * input pin (PrereqGate today; future utility nodes opt in by adding the pin).
	 */
	void CompileUtilityNodes(UEdGraph* Graph, const FString& TagPrefix, TArray<FString>& VisitedAssetPaths, TArray<UQuestlineNode_UtilityBase*>& OutUtilityEdNodes);

	/** Pass 2: route each content node's output pins into the runtime routing sets. */
	void CompileOutputWiring(
		const TArray<UQuestlineNode_ContentBase*>& ContentNodes,
		const TMap<UQuestlineNode_ContentBase*, UQuestNodeBase*>& NodeInstanceMap,
		const FString& TagPrefix,
		const TMap<FName, TArray<FQuestBoundaryCompletion>>& BoundaryCompletionsByPath,
		TArray<FString>& VisitedAssetPaths);

	/** Resolve entry tags from the graph's Entry node, splitting per-path when applicable. */
	TArray<FName> ResolveEntryTags(
		UEdGraph* Graph,
		const FString& TagPrefix,
		const TMap<FName, TArray<FQuestBoundaryCompletion>>& BoundaryCompletionsByPath,
		TArray<FString>& VisitedAssetPaths,
		TMap<FName, FQuestEntryRouteList>* OutEntryTagsByPath);

	/** GUID-bridge rename detection: chain-collapse existing ledger, add new renames, prune identities. */
	void DetectAndRecordTagRenames(UQuestlineGraph* InGraph, const TMap<FGuid, FName>& OldTagsByGuid);

	/** Shared handler for AND/OR combinator nodes - creates expression node and recurses into all input pins. */
	int32 CompileCombinatorNode(
		EPrerequisiteExpressionType Type,
		UEdGraphNode* Node,
		const FString& TagPrefix,
		TArray<FString>& VisitedAssetPaths,
		TSet<const UEdGraphNode*>& OnPath,
		FPrerequisiteExpression& OutExpression);

	/**
	 * Walks a container content node's (Quest or LinkedQuestline) output pins and builds the per-path
	 * boundary maps for the recursive inner CompileGraph call. For each named outcome pin (and the
	 * Any-Outcome pin), computes outer-side destination tags via ResolvePinToTags and accumulates the
	 * container's own wrapper boundary completion (inserted at the front of each list for innermost-
	 * first cascade order through nested containers).
	 */
	void ComputeInnerBoundaryMaps(
		UQuestlineNode_ContentBase* ContentNode,
		const FString& TagPrefix,
		const FString& Label,
		const TMap<FName, TArray<FQuestBoundaryCompletion>>& BoundaryCompletionsByPath,
		TArray<FString>& VisitedAssetPaths,
		TMap<FName, TArray<FQuestBoundaryCompletion>>& OutBoundaryCompletionsByPath);
	
	/** Authoring root, used for asset identity and diagnostics while building into PendingGraph. */
	UQuestlineGraph* RootGraph = nullptr;
	UQuestlineGraph* PendingGraph = nullptr;
	// Boundary discovery runs during registration, before sibling addresses exist.
	bool bCollectingBoundaries = false;
	bool FinishRouting(const UEdGraph* Root, const FString& Prefix, TArray<FString>& VisitedAssetPaths);

	bool PublishCompiledGraph(UQuestlineGraph& Asset, UQuestlineGraph& Pending);
	static FSoftObjectPath FindLegacyPlacementSource(const UQuestlineGraph& Parent,
		const FSoftObjectPath& ParentPath, const UQuestNodeBase& Placement,
		TFunctionRef<const UQuestlineGraph*(const UQuestlineGraph*)> ReadSavedGraph);

	/**
	 * Accumulates linked-placement GUIDs as compilation recurses through LinkedQuestline nodes. Combined with each content
	 * node's own GUID at instance assignment time so that multiple placements of the same linked asset produce runtime
	 * instances with distinct QuestContentGuids - required for both rename detection and per-instance save state.
	 * Zero at top-level; push/pop save-restore around each LinkedQuestline recursion.
	 */
	FGuid CurrentOuterGuidChain;

	/** (source, outcome) pairs that reach each destination via direct outcome→Activate wiring (through utilities and Setter.Forward chains). */
	TMap<FName, TSet<FSourcePathKey>> DirectReachesByDest;

	/** (source, outcome) pairs feeding ActivationGroupSetters of each group tag. */
	TMap<FGameplayTag, TSet<FSourcePathKey>> GroupSetterSourcesByTag;

	/** Destinations reached by ActivationGroupGetters of each group tag (via the getter's Forward output chain). */
	TMap<FGameplayTag, TSet<FName>> GroupGetterDestsByTag;

	/**
	 * Setter editor-node lookup keyed by group tag and then by the specific (source, outcome) pair the setter contributes.
	 * Lets the warning emitter identify the setter that actually contributed THIS collision's source rather than picking an
	 * arbitrary setter with a matching tag. Nested TMap avoids a custom hash pair-key.
	 */
	TMap<FGameplayTag, TMap<FSourcePathKey, UEdGraphNode*>> SetterEdNodeByGroupAndSource;

	/**
	 * Getter editor-node lookup keyed by group tag and then by destination tag. Lets the warning emitter identify the specific
	 * getter that reaches THIS collision's destination rather than picking an arbitrary getter with a matching tag - important
	 * when multiple linked assets each contribute a getter for the same group but reach different destinations.
	 */
	TMap<FGameplayTag, TMap<FName, UEdGraphNode*>> GetterEdNodeByGroupAndDest;
	
	/**
	 * Collision test with AnyOutcome absorption: two keys collide when their sources match AND their outcomes match OR either
	 * outcome is invalid (the "any outcome" sentinel). Mirrors UQuestlineGraphSchema::PinsRepresentSameSignal semantics.
	 */
	static bool ParallelPathKeysCollide(const FSourcePathKey& A, const FSourcePathKey& B);

	/** Runs at the end of Compile() to analyze collected data and emit parallel-path warnings. */
	void EmitParallelPathWarnings();
	
	/**
	 * Emits one tokenized Warning-severity message per parallel-path collision. Message format: plain-text preamble with inline
	 * clickable tokens for source, destination, setter, and (first) getter so designers can navigate directly to each offending
	 * node from the Quest Compiler message log. Falls back to plain text for any node ref that didn't resolve.
	 */
	void EmitParallelPathCollisionWarning(const FGameplayTag& GroupTag, const FSourcePathKey& SetterSource, const FSourcePathKey& DirectSource, const FName& DestTag);
	
	/**
	 * Activation Group metadata collection pass - iterates graph nodes for ActivationGroupSetters and ActivationGroupGetters,
	 * walks their input/output chains via the traversal policy, and records setter source-outcome pairs and getter destinations
	 * keyed by group tag. Called from CompileGraph per graph (including recursive linked compiles), so the compiler-level maps
	 * accumulate entries from the entire compile tree.
	 */
	void CollectActivationGroupMetadata(UEdGraph* Graph, const FString& TagPrefix);

	/** Resolve a tri-state resettable flag over the value inherited from above: explicit On/Off wins, Inherit defers. */
	static bool ResolveResettable(EResettableReplay Flag, bool bIncoming);

	/**
	 * Orders two node tags the way the authored walk does - Order Bias, then canvas layout, then name. The one place
	 * this compile decides sibling order; both passes below use it, so the positions and the routing lists cannot
	 * disagree. Delegates the comparison itself to FQuestOrdering::AuthoredSiblingLess and only supplies the lookups.
	 */
	bool AuthoredOrderLess(FName A, FName B) const;

	/**
	 * Walks the compiled graph depth-first from its entry points and stamps each node with its position in the
	 * authored progression. Runs over the routing tables the wiring pass just built rather than re-traversing the
	 * editor graph, so it inherits all the pin, knot and linked-asset resolution already done.
	 *
	 * *** THE POSITION THIS STAMPS IS THE WHOLE AUTHORED ANSWER. *** Depth-first from the entries means a node is
	 * numbered before anything it activates, and visiting each node's successors through AuthoredOrderLess means
	 * biased siblings are numbered in bias order. One integer therefore carries precedence and bias together, and the
	 * runtime comparison needs nothing else - it used to re-derive both from a subtree range and a bias, and those
	 * two answers could contradict each other. See FQuestOrdering's header.
	 *
	 * Order Bias is reached only where the layout is wrong, because designers already arrange parallel branches
	 * vertically and flow horizontally - so ordering costs no new property in the common case.
	 */
	void AssignAuthoredPositions();

	/**
	 * Puts every routing list into authored order, once, after the wiring pass has filled them. Sorting here rather
	 * than at each insertion point means one place decides the order instead of four, and it runs after linked
	 * assets have contributed their tags.
	 *
	 * *** THIS IS WHAT MAKES ARRIVAL ORDER CORRECT FOR FREE. *** A HUD that appends rows as events land was showing
	 * Step Three above Step Two because the cascade iterated in pin-link order - the order the wires happened to be
	 * drawn. Order the cascade and every arrival-order consumer is right without knowing this exists.
	 */
	void SortRoutingByAuthoredOrder();
	
	/**
	 * True if the node compiled under this canonical tag resolved to resettable-replay scope - i.e. its runtime
	 * instance (registered in Pass 1) was stamped resettable. Read at prereq-compile time to mark Leaf_Path leaves
	 * that should read the per-run mirror fact. Unknown tags (utility keys, anything not registered) return false,
	 * so the leaf defaults to registry-read / permanent.
	 */
	bool IsNodeTagResettable(FName CanonicalNodeTag) const;
	
public:
	/** Accumulated compiler messages from the most recent Compile() call. */
	const TArray<TSharedRef<FTokenizedMessage>>& GetMessages() const { return Messages; }
	int32 GetNumErrors() const { return NumErrors; }
	int32 GetNumWarnings() const { return NumWarnings; }
	const TMap<FName, FName>& GetDetectedRenames() const { return DetectedTagRenames; }

	/**
	 * Deterministic compound of two GUIDs; asymmetric so (Outer, Inner) differs from (Inner, Outer). Public so editor
	 * navigation code can mirror the compiler's GUID-chain logic when looking up the editor node corresponding to a
	 * runtime instance whose QuestContentGuid was combined through one or more LinkedQuestline placements.
	 */
	static FGuid CombineGuids(const FGuid& Outer, const FGuid& Inner);
	
	/**
	 * Checksum of everything this questline's compiled output is built from: its own authoring graph plus, transitively,
	 * every questline it links. Stored on the asset at compile time and recomputed when the editor opens it, so the
	 * compile-status indicator can answer whether a compile is actually needed instead of defaulting to "unknown".
	 */
	static uint32 ComputeSourceHash(UQuestlineGraph* Root);
	
};

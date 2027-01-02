// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include <concepts>
#include "Subsystems/GameInstanceSubsystem.h"
#include "GameplayTagContainer.h"
#include "Engine/AssetManager.h"
#include "Quests/QuestlineGraph.h"
#include "Quests/Types/PrerequisiteExpression.h"
#include "Quests/Types/OriginatingEventID.h"
#include "Quests/Types/QuestDeferredCompletion.h"
#include "Quests/Types/QuestObjectiveActivationParams.h"
#include "Quests/Types/QuestObjectiveTriggerContext.h"
#include "Quests/Types/QuestObjectiveRuntimeContext.h"
#include "Quests/Types/QuestResolutionRecord.h"
#include "Quests/Types/QuestRewardPreview.h"
#include "Quests/Types/PrereqLeafSubscription.h"
#include "Quests/Types/QuestAdvancementHold.h"
#include "Quests/Types/QuestEventTypes.h"
#include "Quests/Types/QuestNodeCall.h"
#include "Quests/Types/QuestToDo.h"
#include "Quests/Types/SimpleQuestObjectiveSaveState.h"
#include "QuestManagerSubsystem.generated.h"


struct FQuestGiveBlockedEvent;
struct FQuestProgressRefusedEvent;
struct FQuestGraphResolution;
struct FQuestActivationGroupTriggeredEvent;
struct FQuestActivationRequestEvent;
struct FQuestBlockRequestEvent;
struct FQuestBoundaryCompletion;
struct FQuestClearBlockRequestEvent;
struct FQuestDeactivateRequestEvent;
struct FQuestDeactivatedEvent;
struct FQuestEntryRecordedEvent;
struct FQuestEventPayload;
struct FQuestGiverRegisteredEvent;
struct FQuestGivenEvent;
struct FQuestlineStartRequestEvent;
struct FQuestRewardActivationContext;
struct FQuestResolutionRecordedEvent;
struct FQuestResolveRequestEvent;
struct FSimpleQuestSaveSnapshot;
struct FWorldStateFactAddedEvent;
struct FWorldStateFactRemovedEvent;

struct FInstancedStruct;

enum class EDeactivationSource : uint8;
enum class EQuestActivationBlocker : uint8;
enum class EQuestActivationGuardDecision : uint8;
enum class EQuestActivationProvenance : uint8;
enum class EQuestProgressRequest : uint8;
enum class EQuestStateLeaf : uint8;

class UActivationGroupListenerNode;
class UQuestlineGraph;
class UQuestNodeBase;
class UQuestObjective;
class UQuestPrereqRuleNode;
class UQuestRewardBase;
class UQuestStateSubsystem;
class UQuestStep;
class USignalSubsystem;
class UWorldStateSubsystem;


/**
 * UObject-derived constraint for the soft-loading helpers below. TSoftObjectPtr<T> and TSoftClassPtr<T>
 * already require T to derive from UObject under the hood, but surfacing that as a concept gives clean
 * compile errors at the caller rather than cascading failures inside the template body.
 */
template<typename T>
concept CSoftLoadable = std::derived_from<T, UObject>;

/**
 * Opaque orchestration subsystem for the SimpleQuest runtime. Owns the activation cascade, the lifecycle state machine,
 * the giver-component registry, and the event-handler graph that ties them together. Friend-only writer to
 * UQuestStateSubsystem - the manager IS the writer, QSS is the reader. Friend-only consumer of the SimpleCore
 * subsystems (USignalSubsystem for publish/subscribe routing, UWorldStateSubsystem for boolean state facts) - the
 * manager pushes facts and publishes events as quest lifecycle transitions fire.
 *
 * ARCHITECTURAL CONTRACT - adopters do NOT reach into this subsystem directly. The public BP-callable surface lives on
 * USimpleQuestBlueprintLibrary (request-side: ActivateQuestlineGraph, BlockQuest, DeactivateQuest, GiveQuest, etc.)
 * and on UQuestStateSubsystem (read-side: GetQuestResolution, QueryQuestActivationBlockers, GetDisplayName, etc.).
 * The manager's own surface is intentionally internal - orchestration logic is not part of the adopter contract, and
 * exposing it would couple adopter code to implementation details the framework reserves the right to evolve.
 *
 * Internal responsibilities:
 *   - Quest lifecycle orchestration: PendingGiver → Live → Resolved (or Deactivated), with prereq gating, multi-tag
 *     cascade deduplication, and container Live derivation from inner-Step state.
 *   - Activation cascade routing: walks each registered graph's compiled NextNodesByPath / NextNodesOnAnyOutcome tables
 *     to deliver outcomes from completing nodes to their downstream destinations.
 *   - Boundary completion firing: emits wrapper-level resolutions when an inner-graph outcome crosses a LinkedQuestline
 *     boundary so consumers subscribed at the wrapper see the resolution at the wrapper's perspective.
 *   - Loaded-instance registry (LoadedNodeInstances): maps every registered tag perspective (canonical +
 *     AssetScopedAliasTag) to its runtime UQuestNodeBase, with deduplication so one logical authored node produces
 *     one runtime instance even when compiled into multiple assets via LinkedQuestline.
 *   - Giver-component registration: actors with UQuestGiverComponent register on BeginPlay, match against compiled
 *     quest tags, and have their availability re-evaluated as prereq state changes.
 *   - Async-load orchestration: reachability-walks loaded graphs' OutwardSetterGroupTags against the project-wide
 *     listener-graph index to async-load listener-bearing graphs on demand rather than at startup.
 *   - Fact + event push to SimpleCore: WorldState boolean facts (Started / Live / Resolved / Deactivated) and bus
 *     events (FQuestStartedEvent, FQuestEndedEvent, FQuestActivationFailedEvent, etc.) for every registered perspective
 *     so any-perspective queries and subscribers see consistent state.
 *   - Pushes display data into UQuestStateSubsystem's registry at graph-registration time so adopter UI queries
 *     (GetDisplayName / GetDisplayDescription / GetDisplayData) resolve without crossing the manager boundary.
 *
 * Naming convention mirrored across SimpleCore + SimpleQuest: "Manager Subsystem" denotes opaque orchestration with
 * limited public surface; "State Subsystem" denotes a public query registry the manager writes to via friend access.
 * See UQuestStateSubsystem for the read-side counterpart and the two-layer state architecture rationale.
 */
UCLASS(Blueprintable, config = Game)
class SIMPLEQUEST_API UQuestManagerSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

	friend class USimpleQuestBlueprintLibrary;
	
	/**
	 * PIE debug overlay. Maps a resolved runtime tag back to its registered instance to evaluate live prerequisite state.
	 * Reaches in rather than the manager growing public API for one consumer, matching the Blueprint library above.
	 */
	friend class FQuestPIEDebugChannel;
	
	/**
	 * Advancement-hold tests. Reaches in for the same reason the debug channel does: the hold API is protected because
	 * it shares a class with the replacement-orchestrator variation points, not because holds are internal.
	 */
	friend class FQuestAdvancementHoldTestAccess;
	
	/** Run-teardown tests. Same reason: the teardown is private, and the hold API it exercises is protected. */
	friend class FQuestRunTeardownTestAccess;

	/** Step-gate tests. Registers a questline built in code and reads the held completions to check what holds them. */
	friend class FQuestStepGateTestAccess;

	/**
	 * Deferred activations ask whether a hold applies before going live and have the manager listen for their prerequisite, and utility
	 * nodes do their work through the to-do list.
	 */
	friend class UQuestNodeBase;

	/** Keeps the last completion it passed on in its game's record of it. */
	friend class UPrereqGateNode;

	/** These have the manager listen to the bus on their behalf. */
	friend class UActivationGroupListenerNode;
	friend class UQuestPrereqRuleNode;

	/** These put work of their own on the to-do list. */
	friend class UCountingQuestObjective;
	friend class UQuestRewardNode;
	friend class UQuestStep;
	friend struct FScopedQuestToDo;
	friend struct FScopedQuestNodeActing;
	friend struct FScopedQuestActivationContext;
	
public:
	/**
	 * Whether this event is still going to be published about something that is already in world state. Facts are written before the events
	 * that announce them, so there is a moment in between, and a save can be made in that moment. A component that registers then will hear
	 * the event itself, so catch-up leaves it out.
	 */
	bool IsStillToBeTold(FGameplayTag QuestTag, EQuestLifecycleEventType EventType) const;

protected:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;

	/**
	 * Registers a graph's compiled node instances into LoadedNodeInstances WITHOUT firing entry nodes.
	 * Calls OnRegisteredWithManager (so e.g. UActivationGroupListenerNode can have this manager listen
	 * for its group for as long as the manager lives), and the
	 * container-classification push to UQuestStateSubsystem. Used by both
	 * ActivateQuestlineGraph (which calls this then fires entry tags) and the startup autoload path for
	 * listener-bearing graphs picked up via HasActivationGroupListener asset registry scan. A node already
	 * registered is skipped, but the rest runs again, so callers must deduplicate.
	 */
	virtual void RegisterQuestlineGraph(UQuestlineGraph* Graph);
	
	/** Registers all compiled node instances from the graph into LoadedNodeInstances and activates its entry nodes. */
	virtual void ActivateQuestlineGraph(UQuestlineGraph* Graph, const FQuestObjectiveActivationParams& Params = FQuestObjectiveActivationParams());

	/**
	 * Load-time counterpart to ActivateQuestlineGraph. Registers the graph's compiled instances, then - instead of
	 * firing entry nodes - reconstitutes the live objective on every Step the restored WorldState marks Live, replaying
	 * it from the saved entry snapshot with EQuestActivationProvenance::Restored. No lifecycle events, no entry records,
	 * no forward cascades: a loaded game rebuilds the exact Live set the save described rather than re-running the graph
	 * from its entries. If the game was saved from inside an event, what was still to come then carries on (CarryOnIfRestored),
	 * and that does publish. A completion that was waiting when the game was saved goes back to waiting, and goes through here if
	 * nothing holds it any more. Call after UQuestStateSubsystem::ApplySnapshot has restored facts + registries. Safe to call on
	 * every questline graph - graphs the save left dormant simply register and instantiate nothing. Designer-facing
	 * counterpart: USimpleQuestBlueprintLibrary::RestoreQuestline.
	 */
	virtual void RestoreQuestlineGraph(UQuestlineGraph* Graph);

	/**
	 * Restores every graph in the pending-restore stash (set by ApplyQuestSnapshot): async-loads each and rebuilds its
	 * live / deferred / accumulator state. Drives both the manual RestoreQuestGraphs BP node and the auto-consume flush.
	 */
	virtual void RestorePendingGraphs();

	/**
	 * Arms a one-shot auto-restore: the pending stash flushes automatically when the next game world initializes (i.e.
	 * after the consumer's OpenLevel), so the load path is just ApplyQuestSnapshot -> OpenLevel with no per-level node.
	 * Set by ApplyQuestSnapshot's bRestoreOnNextLevelLoad. Idempotent; cleared on flush or Deinitialize.
	 */
	virtual void ArmRestoreOnNextLevelLoad();

	/**
	 * Looks up the instance for NodeTagName in LoadedNodeInstances and activates it. Stamps Provenance onto what the
	 * destination is activated with (Pending, on this game's record of it) so it rides through ActivateInternal onto Received;
	 * HandleOnNodeStarted then captures it on the FQuestEntryArrival snapshot the state subsystem persists, giving
	 * catch-up subscribers and save/load reconstitution access to "how was this activation initiated?"
	 *
	 * Provenance is required at every call site by design. A defaulted Unknown value would propagate silently into
	 * the historical record; making the value explicit forces a deliberate decision at every entry point. Forgotten
	 * call sites become compile errors instead of inscrutable Unknown stamps in the registry.
	 *
	 * @param NodeTagName         FName key into LoadedNodeInstances. Resolved to FGameplayTag via UGameplayTagsManager
	 *                            for runtime operations. Logs a warning and no-ops if no instance is loaded under
	 *                            this key.
	 * @param Provenance          How this activation was initiated. InitialEntry for graph entry-tag fires at startup;
	 *                            GiverGate for HandleGiveQuestEvent's give-completion re-activation; ChainCascade for
	 *                            outcome / forward / deactivation routing from another node; ExternalAPI for
	 *                            FQuestActivationRequestEvent and programmatic / procedural / save-rehydration paths.
	 * @param IncomingOutcomeTag  Outcome from the parent node for per-path entry routing in UQuest container nodes.
     *                            Stamped onto the record's Pending.IncomingOutcomeTag and consumed by the wrapper's
	 *                            inner-entry routing. Invalid (default) for non-cascade activations.
	 * @param IncomingSourceTag   FName of the specific parent source whose outcome fired. UQuest entry routing filters
	 *                            source-qualified entries against this tag so only the matching spec's entry step
	 *                            fires - enables per-source routing on duplicate paths. NAME_None (default) for
	 *                            non-cascade activations.
	 * @param bBypassGiverGate    When true, routes past the giver gate to Live without entering PendingGiver. Set by
	 *                            HandleGiveQuestEvent's give-completion re-activation; the player has already accepted,
	 *                            so re-entering PendingGiver would be incorrect. The structural giver-gated set still
	 *                            contains the tag for the next loop iteration / external re-activation. Defaults to
	 *                            false for all non-give paths.
	 * @param bBypassPrerequisites  When true, a Quest starts whatever its prerequisites say, and stops waiting if an earlier
	 *                            activation left it waiting. Makes no difference for a Step, whose prerequisites gate its
	 *                            progress or its completion instead. Set by Activate Quest.
	 *
	 * @see UQuestStateSubsystem::RecordEntry
	 * @see UQuestManagerSubsystem::HandleOnNodeStarted
	 * @see FQuestObjectiveRuntimeContext::Provenance
	 */
	virtual void ActivateNodeByTag(
		FName NodeTagName,
		EQuestActivationProvenance Provenance,
		FGameplayTag IncomingOutcomeTag = FGameplayTag(),
		FName IncomingSourceTag = NAME_None,
		bool bBypassGiverGate = false,
		bool bBypassPrerequisites = false);

	/**
	 * Pauses quest advancement under QuestTag until every hold placed on it is released.
	 *
	 * THE FRAMEWORK OWNS SUSPEND AND RESUME. IT DOES NOT OWN PACING. There is no delay, timer, or per-node setting
	 * here on purpose - how long a pause lasts is a game decision, and a game that wants one already has timers.
	 *
	 * MATCHING IS EXACT-OR-ANCESTOR, ACROSS EVERY TAG PERSPECTIVE a node answers to. Tag ancestry mirrors containment,
	 * so holding any container holds everything inside it, and holding a questline's root tag holds the whole
	 * questline as the top case of that same rule.
	 *
	 * ONLY CASCADE ACTIVATIONS ARE HELD. A player accepting a quest from a giver still works while a hold is in force;
	 * pacing is about what follows a completion, not about refusing input. Resolve Quest with Force Forward Activation also
	 * gets through: what the quest it completes leads to starts at once, and the hold still keeps back everything else.
	 *
	 * CALL THIS FROM SERVER-SIDE GAME CODE. A hold must exist before the cascade runs, and the cascade is
	 * authority-side. In a networked game a client observing a completion and holding is not merely racy - it is late
	 * every time, because the client's event derives from a fact that has already replicated, which means the server
	 * has already advanced. Client-driven pacing has to request the hold ahead of the transition.
	 *
	 * @param QuestTag           Content to pause. A node tag, a container tag, or a questline's identity tag.
	 * @param Reason             Free-form label. Surfaces in the log and in GetActiveHoldReasons; a stuck hold is
	 *                           otherwise undiagnosable, which is the whole reason this is required rather than optional.
	 * @param bHoldDeactivation  Whether deactivation chains pause too. Defaults true so a hold means "pause
	 *                           advancement" without qualification. Pass false when deactivation routes are corrective
	 *                           cleanup that should proceed while forward progress waits.
	 * @return                   Handle to pass to ReleaseQuestAdvancement. Invalid if QuestTag was invalid.
	 */
	virtual FQuestAdvancementHold HoldQuestAdvancement(FGameplayTag QuestTag, FName Reason, bool bHoldDeactivation = true);

	/**
	 * Releases one hold. Advancement resumes only when the LAST hold on a tag clears, so an audio hold and a cutscene
	 * hold compose without either knowing the other exists. Releasing an already-released handle is a no-op.
	 */
	virtual void ReleaseQuestAdvancement(const FQuestAdvancementHold& Hold);

	/** True when any hold currently reaches QuestTag, whether placed on it or on a container above it. */
	virtual bool IsQuestAdvancementHeld(FGameplayTag QuestTag) const;

	/** Reasons for every hold currently reaching QuestTag. For debug surfaces and for diagnosing a pause that will not end. */
	virtual TArray<FName> GetActiveHoldReasons(FGameplayTag QuestTag) const;

	/**
	 * Releases every hold and replays everything parked. Returns how many holds were dropped.
	 *
	 * For a teardown. A save doesn't release anything: the game being saved keeps its holds, and the save has what they
	 * delay but not the holds. So pacing does not survive a save/load boundary. A save that restored a pause would
	 * restore a game that looks stuck, because whatever placed the hold isn't there to release it.
	 */
	virtual int32 ReleaseAllQuestAdvancementHolds();
		
	/**
	 * Completes a node, then chains to the next ones, using tag-based routing from NextNodesByPath / NextNodesOnAnyOutcome.
	 * Source is External when Resolve Quest completes the node. InheritedForward is then what its caller passed, and it goes out
	 * in place of what a Step's own objective would have passed on.
	 */
	virtual void ChainToNextNodes(
		const UQuestNodeBase* CompletedNode,
		FGameplayTag OutcomeTag,
		FName PathIdentity,
		const FOriginatingEventID& OriginatingEventID = FOriginatingEventID(),
		const FQuestObjectiveActivationParams& InheritedForward = FQuestObjectiveActivationParams(),
		EQuestResolutionSource Source = EQuestResolutionSource::Graph);

	/**
	 * Resolve the rewards a completing node advertises on an outcome path (backs USimpleQuestBlueprintLibrary::
	 * the advertisement queries). Looks the node up by ContentTag, reads its compile-time ReachableRewardsByPath,
	 * resolves each reward-node key to its live instance, and aggregates DescribeReward. Pure: no grant, no event.
	 * PathIdentity is the compile-time path key (a static outcome's tag-name, a dynamic PathName, or NAME_None for
	 * any-outcome); resolved from the caller's outcome tag by the library.
	 */
	virtual TArray<FQuestRewardPreview> ResolveAdvertisedRewards(FGameplayTag ContentTag, FName PathIdentity, AActor* Viewer, bool bIncludeAnyOutcome) const;

	/**
	 * Live twin of the cold asset query - previews a RUNNING questline's questline-level rewards per outcome. Resolves
	 * the identity tag to its live graph (LiveGraphsByIdentity, the same registry delivery uses) and describes each
	 * authored reward. For HUD/journal on an active questline. Backs USimpleQuestBlueprintLibrary.
	 */
	virtual TMap<FGameplayTag, FQuestRewardPreviewList> ResolveQuestlineRewards(FGameplayTag QuestlineTag, AActor* Viewer) const;
	
	/**
	 * Everything a tag pays on completion, keyed by the outcome that pays it - rewards wired into the graph AND the
	 * questline's own completion rewards, merged into one answer. Backs the Blueprint library's Get Advertised Rewards.
	 *
	 * TAKES WHATEVER TAG THE CALLER HAS: a Step, a container, a linked placement, or a questline identity. The node
	 * channel comes from that tag's own reachability manifest; the questline channel is delegated to
	 * ResolveQuestlineRewards, which resolves a placement's CONTEXTUAL tag to its inner asset IDENTITY through
	 * LinkedInnerIdentityTag. Choosing between those channels used to be the CALLER's job, and required knowing
	 * node-versus-asset and contextual-versus-identity in order to ask a single question.
	 *
	 * *** SimpleQuest.Outcome.AnyOutcome IS A KEY IN ITS OWN RIGHT, NOT FOLDED INTO THE NAMED OUTCOMES. *** Completing
	 * with outcome X pays X's list PLUS the Any-Outcome list, which is exactly how delivery grants them -
	 * CompleteQuestline looks the two up separately and grants both. So the union of one outcome with
	 * Any-Outcome is a real total, while the sum of the whole map is a number no completion ever pays.
	 *
	 * Every preview carries SourceTag (which completion it was resolved from) and RewardGuid (which reward produced
	 * it), so a merged list stays traceable and a UI that re-queries keeps its identities across refreshes.
	 *
	 * PURE: computes previews for the Viewer, grants nothing, publishes nothing. An outcome with no rewards has no key
	 * rather than an empty list; a tag with no loaded node yields an empty map, and the Verbose log says which.
	 */
	TMap<FGameplayTag, FQuestRewardPreviewList> ResolveAllRewards(FGameplayTag Tag, AActor* Viewer) const;

	/**
	 * Whole-node advertised rewards, grouped by outcome - every static-outcome path of a completing node and what each
	 * pays, PLUS the any-outcome rewards merged into each (any-outcome fires on every completion, so that's the truthful
	 * "complete via this outcome, get this" picture). Backs USimpleQuestBlueprintLibrary::GetAdvertisedRewards.
	 *
	 * BOUNDARY-APPROACH CAVEAT (0.6): the manifest keys on FName PathIdentity; this resolves PathIdentity -> outcome tag
	 * for STATIC outcomes only (RequestGameplayTag). Dynamic PathNames have no compile-time tag and are DROPPED (consistent
	 * with the dynamic-paths-not-BP-previewable boundary). The Path/Outcome un-fuse (0.7 opener) makes this exact + simpler.
	 */
	virtual TMap<FGameplayTag, FQuestRewardPreviewList> ResolveAllAdvertisedRewardsByOutcome(FGameplayTag ContentTag, AActor* Viewer) const;

	// ── Save / load + reset orchestration seam ──────────────────────────────────────────────────────────────────
	// The library (the manager's one friend + facade) drives these. They're the override points a replacement
	// orchestrator with different persistence/reset semantics re-implements. Protected virtual, not public - the
	// black box exposes no public API; only the friend library and subclasses reach them.

	/** Completion tally for a quest. Backs USimpleQuestBlueprintLibrary::GetQuestCompletionCount. */
	virtual int32 GetQuestCompletionCount(FGameplayTag QuestTag) const;

	/**
	 * The questline graphs the manager has registered or reachability-warmed this session, by soft path. Captured into
	 * the save snapshot (CaptureQuestState) so RestoreQuestState can drive graph restore off the save itself rather than
	 * a caller-maintained asset list. A superset of the graphs with live state - dormant entries restore to a no-op.
	 */
	virtual const TSet<FSoftObjectPath>& GetKnownLoadedGraphPaths() const { return KnownLoadedGraphPaths; }

	/** GetKnownLoadedGraphPaths, and any that came with a load and are still to be restored. */
	TArray<FSoftObjectPath> GetGraphsToSave() const;

	/** Stashes the snapshot's active-graph list + deferred-activation set + objective states for a level-transition restore. */
	virtual void StashPendingRestore(const TArray<FSoftObjectPath>& Graphs, const TMap<FGuid, FQuestObjectiveRuntimeContext>& Deferred,
		const TMap<FGuid, FSimpleQuestObjectiveSaveState>& ObjectiveStates)
	{
		PendingRestoreGraphs = Graphs;
		PendingDeferredActivations = Deferred;
		PendingObjectiveStates = ObjectiveStates;
	}

	/** The prereq-deferred activations currently armed on loaded nodes, keyed by contextual tag. Read by snapshot capture. */
	virtual TMap<FGuid, FQuestObjectiveRuntimeContext> CaptureDeferredActivations() const;

	/** Per-instance objective progress on live objectives, keyed by owning-Step QuestContentGuid. Read by snapshot capture. */
	virtual TMap<FGuid, FSimpleQuestObjectiveSaveState> CaptureObjectiveStates() const;

	/** Adds what no fact records to a save: which quests are running, and the outcomes decided for quests that can't complete yet. */
	virtual void CaptureRunState(FSimpleQuestSaveSnapshot& Snapshot) const;

	/** Takes both back from a save, once its facts are in place. */
	virtual void RestoreRunState(const FSimpleQuestSaveSnapshot& Snapshot);

	/**
	 * The live node instance registered under Tag, or null when nothing is registered for it. Accepts any perspective the
	 * registry is keyed under: registration adds the canonical tag and every asset-scoped alias, all pointing at the same
	 * instance, so a caller does not need to resolve to canonical form first.
	 *
	 * Part of the replacement contract: an orchestrator that maintains its own registry instead of LoadedNodeInstances must
	 * override this, or editor tooling and any other introspection will silently report against a registry it no longer fills.
	 */
	virtual const UQuestNodeBase* FindNodeInstance(FGameplayTag Tag) const { return LoadedNodeInstances.FindRef(Tag.GetTagName()); }

	/**
	 * The live node instance whose authored guid is AuthoredNodeGuid, or null. For nodes with no tag to be registered
	 * under - utility nodes such as a Prerequisite Gate, which carry a prerequisite expression but no lifecycle - the guid
	 * is the only handle. An authored node placed in several compile contexts registers one instance per placement, all
	 * sharing the guid; this returns the first found. A linear scan, sized for editor tooling. Same replacement-contract
	 * note as FindNodeInstance.
	 */
	virtual const UQuestNodeBase* FindNodeInstanceByAuthoredGuid(const FGuid& AuthoredNodeGuid) const;

	/**
	 * What every function on a quest node is handed: the game this manager is running in. Nothing else can make one, so every call
	 * into a node comes from here or from a class derived from this one.
	 */
	FQuestNodeCall MakeNodeCall() const { return FQuestNodeCall(GetGameInstance()); }

	/**
	 * The contextual tags of every registered placement of a linked questline asset - the running copies of AssetIdentityTag.
	 * Empty when nothing places it, which includes an asset running standalone under its own identity.
	 *
	 * A placement carries the identity of the asset it placed; content inside a linked asset carries asset-scoped aliases
	 * instead, so this matches the wrappers only. Editor tooling asks it to answer "which of these am I looking at": an asset
	 * placed more than once has one authored node per Step and several running instances of it. A linear scan, sized for
	 * editor tooling. Same replacement-contract note as FindNodeInstance.
	 */
	virtual TArray<FGameplayTag> FindPlacementsOfAsset(FGameplayTag AssetIdentityTag) const;

	/**
	 * Clears what a quest's last run left: the fact for every path it has resolved through, Deactivated, and, for a Quest or questline with
	 * Resettable Replay on, which of its Start pins have fired. Its history stays. Does nothing while the quest is Live.
	 */
	virtual void ResetQuestRunState(FGameplayTag QuestTag);
	
	/**
	 * Ends a questline's current run and keeps its history. Backs USimpleQuestBlueprintLibrary::EndQuestlineRun. Every Live
	 * or PendingGiver node in the graph, and every Quest that has started and not finished, is deactivated with
	 * EDeactivationSource::RunEnded, which observers hear and which fires nothing wired to a Deactivated output; every armed
	 * node is disarmed, utility nodes included; parked activations, holds on the graph's tags, and outcomes that Resolve
	 * Quest stored are dropped; the transient facts the run leaves behind (Deactivated, Blocked) and its path mirrors are
	 * cleared. Started, Completed, and the resolution registry are untouched, so the questline still reads as having run.
	 * Yields to a pending save restore, as ActivateQuestlineGraph does.
	 */
	virtual void EndQuestlineRun(UQuestlineGraph* Graph);

	/** Ends every registered run without publishing, ahead of a snapshot replacing the state they were built from. */
	virtual void EndAllQuestlineRuns();

	/**
	 * Returns SimpleQuest to a new game: ends every run, applies an empty snapshot (no facts, no history, quest time zero),
	 * and drops any staged restore. Backs USimpleQuestBlueprintLibrary::ResetQuestState.
	 */
	virtual void ResetQuestState();

	/**
	 * Fills the state subsystem's catalog from a questline's compiled data and does nothing else. Writes each node's tag, its
	 * aliases, whether it is a container, the asset a placement speaks for, its display data, and its ordering keys, plus the
	 * questline's own display record: the records RegisterQuestlineGraph writes, so queries and catch-up answer the same way.
	 * No node is registered, reset, or bound, no prerequisite rule starts watching, and nothing subscribes, so the questline
	 * can't run here. For a game that shows quests which run somewhere else, such as a network client whose quest surfaces
	 * catch up to the server's facts. Safe to repeat, and safe on a questline that is registered and running, here or in
	 * another game instance: nothing is written onto its nodes.
	 */
	void DescribeQuestlineGraph(const UQuestlineGraph* Graph) const;

	/**
	 * Every compiled questline asset that no other asset places: the assets whose own compile runs when they start. A placed
	 * asset is inlined into the compile of the asset that places it, where its own spellings are aliases, so describing or
	 * preloading it on its own would list its nodes twice. Read from asset registry tags; loads nothing. Empty until the
	 * asset registry has finished scanning.
	 */
	TArray<FAssetData> GetRootQuestlineAssets() const;

private:
	void LoadCompiledDisplayIni() const;
	
	/**
	 * The quest clock, for every timestamp this subsystem records. One accessor so the fourteen stamp sites share a
	 * domain and cannot drift back to world time. Zero before the state subsystem is resolved.
	 */
	double QuestNow() const;

	void CheckQuestObjectives(FGameplayTag Channel, const FInstancedStruct& RawEvent);

	/**
	 * The one gate on a running Step's progress. Trigger fires ask it through CheckQuestObjectives, and the live objective asks it
	 * through UQuestStep::AllowObjectiveProgress. Block refuses every request. Prerequisites refuse only input, and only under
	 * Gate Progression; a completion they can't stop here is held by HandleOnNodeCompleted.
	 *
	 * Returns true if the request may go through. Otherwise publishes FQuestProgressRefusedEvent with the reason, then returns
	 * false. A refusal is final: nothing is kept to replay, and the next request asks again.
	 *
	 * bCompletionHeld is for a trigger fire at a Step whose objective has completed and whose completion is waiting. The fire is
	 * refused with what the completion waits on, so prerequisites are read under either gate setting.
	 */
	bool AllowStepProgress(const UQuestStep* Step, EQuestProgressRequest Request, const FQuestObjectiveTriggerContext& Context,
		bool bCompletionHeld = false);

	/** Returns and clears the stashed active-graph list. RestoreQuestGraphs drives per-graph restore from it. */
	TArray<FSoftObjectPath> ConsumePendingRestoreGraphs() { return MoveTemp(PendingRestoreGraphs); }

	void HandleWorldInitForRestore(UWorld* World, const UWorld::InitializationValues IVS);
	void DisarmRestoreOnNextLevelLoad();

	bool bRestoreArmed = false;
	FDelegateHandle PostWorldInitHandle;
	TWeakObjectPtr<UWorld> ArmedFromWorld;
	
	/**
	 * Node instances from all loaded questline graph assets, keyed by tag. Populated by ActivateQuestlineGraph. Held as const: every game
	 * in the process shares these nodes, so nothing a game does writes to one.
	 */
	UPROPERTY()
	TMap<FName, TObjectPtr<const UQuestNodeBase>> LoadedNodeInstances;

	/**
	 * What this game knows about each placement that no fact says, by the placement's ID (UQuestNodeBase::GetQuestGuid).
	 *
	 * The nodes in LoadedNodeInstances are the questline asset's own, shared with every other game in the process that runs the
	 * questline. So nothing one game learns about a node is kept on the node: it is kept here. A placement gets a record the first time
	 * there is something to say about it. A save writes the records out (CaptureToDo), and a load brings each one back as its questline
	 * is restored (TakeSavedState).
	 */
	UPROPERTY()
	TMap<FGuid, FQuestToDoNodeState> NodeRecords;

	/** This game's record for a placement, made if there isn't one yet. For writing: use ReadRecord to read. */
	FQuestToDoNodeState& RecordOf(const UQuestNodeBase& Node);

	/** This game's record for a placement, or an empty one if nothing has been said about it yet. Never makes one. */
	const FQuestToDoNodeState& ReadRecord(const UQuestNodeBase& Node) const;

	/**
	 * Quests, and questlines started on their own, that have started and haven't finished since. Live can't answer that: a Quest is
	 * Live only while something inside it is, so one whose content is still waiting on a prerequisite isn't. Never holds a Step.
	 */
	TSet<FGameplayTag> UnfinishedRuns;

	/** What is being ended right now. Nothing here can be started, resolved, or completed through an exit until that is done. */
	TSet<const UQuestNodeBase*> EndingNodes;
	TSet<FGameplayTag> EndingQuestlines;

	/** True while a new game or a load is ending every run. Not even a reward is granted then. */
	bool bReplacingState = false;

	/**
	 * Goes up by one whenever a Step or a Quest starts a run, and whenever something ends a quest from outside: Deactivate Quest, Resolve
	 * Quest, a run ending, a new game, or a load. It says what came before what, and nothing about time.
	 *
	 * Every event runs its subscribers on the spot, so any of those can happen in the middle of a start or a completion. Whatever is
	 * under way remembers this number from when it began, always in a variable called Since, and compares it with the ones below and on
	 * each placement's record (NodeRecords) to find out what ended in the meantime.
	 *
	 * A start is counted because a quest that completes is ended by nothing from outside, so no ending is noted for it. If it then
	 * starts again, the record's StartedAt is how what is left of the last run is told from the new one.
	 */
	int32 StartsAndEndingsSoFar = 0;

	/** StartsAndEndingsSoFar when a new game or a load last ended every run. */
	int32 StateReplacedAt = 0;

	/** StartsAndEndingsSoFar when each questline that was started on its own was last ended. It has no node, so it has no record. */
	TMap<FGameplayTag, int32> QuestlineEndedAt;

	/** One active advancement hold. Plain struct, not reflected - it holds no UObject references, so GC has no stake. */
	struct FQuestHoldRecord
	{
		FGameplayTag QuestTag;
		FName        Reason;
		bool         bHoldDeactivation = true;
		double       PlacedAtSeconds = 0.0;

		/** Latched once the abandonment warning has fired, so a stuck hold reports itself once rather than forever. */
		bool         bWarned = false;
	};

	/** Active holds by id. Authority-side mechanism - never replicates; the Held FACT is what clients see. */
	TMap<int32, FQuestHoldRecord> ActiveHolds;

	/** Runs only while something is held; see CheckForAbandonedHolds, which starts nothing and stops itself. */
	FTimerHandle AbandonedHoldTimer;

	/** Timer entry. Reads the clock, delegates, and clears its own timer when nothing is held. */
	void CheckForAbandonedHolds();

	/**
	 * The comparison itself, taking the current time rather than fetching it. That is what lets a test hand it a time
	 * far past a hold's placement and call it directly, with no world to advance.
	 */
	void WarnOnHoldsOlderThan(double NowSeconds);

	/** Monotonic. Zero is never issued, so a default-constructed FQuestAdvancementHold can never match a live hold. */
	int32 NextHoldId = 1;

	/** What holds are keeping back, as FollowWire items in arrival order. Releasing a hold puts them on the to-do list in that order. */
	UPROPERTY(Transient)
	TArray<FQuestToDo> ParkedActivations;

	/**
	 * The quest that Force Forward Activation is completing right now, or None. No hold keeps back what its outcome leads to. Holds still
	 * keep back everything else, such as what a Quest leads to that completes because this one reached its exit.
	 */
	FName ForcedThroughHolds = NAME_None;

	/** Would this activation be held? Cascade provenances only; see the hold API for the matching rules. */
	bool ShouldHoldActivation(const UQuestNodeBase* Instance, FName NodeTagName, EQuestActivationProvenance Provenance, FName IncomingSourceTag) const;

	/** True when HoldTag equals, or is an ancestor of, any tag perspective this node answers to. */
	bool NodeMatchesHoldTag(const UQuestNodeBase* Instance, FName NodeTagName, FGameplayTag HoldTag) const;

	/** Re-enters ActivateNodeByTag for every parked entry, in arrival order. Clears the queue first so it cannot loop. */
	void ReplayParkedActivations();

	/** Tells every prerequisite-deferred node to re-evaluate. Called when a hold clears; see the function body. */
	void RetryDeferredActivations();

	/** Drops every hold on a quest whose run is being torn down, warning per hold. One that only completes keeps its holds until they're released. */
	void ClearHoldsForEndedQuest(FGameplayTag QuestTag);

	/** Recomputes the Held fact for one tag from the surviving holds. Removes it when the last hold on that tag clears. */
	void RefreshHeldFact(FGameplayTag QuestTag);

	/**
	 * Live questlines by their identity tag (SimpleQuest.Questline.<EffectiveID>), populated in RegisterQuestlineGraph.
	 * The manager otherwise tracks only soft paths (KnownLoadedGraphPaths), not graph pointers - this is the one place
	 * it holds a graph ref, so questline-level reward delivery can resolve a resolution's GraphTag back to the asset and
	 * read its QuestlineRewards. Weak so an unloaded graph drops out without dangling.
	 */
	TMap<FGameplayTag, TWeakObjectPtr<UQuestlineGraph>> LiveGraphsByIdentity;

	/**
	 * Questline-level rewards by questline-asset identity tag name, flattened from every registered graph's
	 * CompiledQuestlineRewards (a graph contributes its own identity plus each linked questline inlined into it).
	 * Delivery (CompleteQuestline) and the reward queries read this by a resolution's GraphTag, so an embedded
	 * questline's rewards resolve without its source asset - which is never loaded at runtime. Populated in
	 * RegisterQuestlineGraph alongside LiveGraphsByIdentity.
	 *
	 * A UPROPERTY for the same reason LoadedNodeInstances is one: these are the objects the manager grants from, so it
	 * must own a reference to them. Recompiling a registered graph while a play session is running moves the previous
	 * compile's rewards into the transient package and drops them from the asset. The node instances survive that because
	 * this subsystem references them; the rewards have to survive the same way, or the next questline completion grants
	 * from freed memory.
	 */
	UPROPERTY()
	TMap<FName, FQuestCompiledQuestlineRewards> LiveQuestlineRewardsByIdentity;

	/**
	 * Resolves a perspective-form FGameplayTag to the canonical (Instance->GetContextualTag()) the runtime uses
	 * for state facts and registry entries. Layer 2 deduplication populates LoadedNodeInstances under the canonical key
	 * AND every alias key (all pointing at the same instance), so any-perspective input here resolves the same
	 * instance, and the instance's ContextualTag is always the canonical regardless of which key was used to
	 * look it up.
	 *
	 * Request-side BP APIs (DeactivateQuest, BlockQuest, ClearBlockedQuest, ResolveQuest) receive user-authored
	 * tags that may be any perspective. State facts are written and queried at the canonical, so handlers MUST
	 * resolve before acting - otherwise IsActiveLifecycle / IsBlocked / IsTerminal queries miss, and AddFact
	 * writes leak to alias-perspective fact tags that no query will ever read.
	 *
	 * Pass-through behavior: returns InputTag unchanged if not in LoadedNodeInstances (legacy, external,
	 * pre-registration, or unregistered tag). Callers must still handle any invalid-tag fallthrough.
	 */
	FGameplayTag ResolveToCanonicalTag(FGameplayTag InputTag) const;

	/**
	 * Resolves an adopter-supplied tag to the single canonical instance a mutation should target. Mutations are
	 * instance-specific: a contextual tag (or a class-channel alias with a single placement) resolves to that one
	 * instance; an alias shared by multiple placements is ambiguous - which instance? - and is refused with a
	 * Warning. Returns an invalid tag on refusal so callers fall through their existing invalid-tag guard.
	 */
	FGameplayTag ResolveSingleCanonicalForMutation(FGameplayTag InputTag) const;

	/**
	 * What a request naming a questline's own tag acts on: the questline itself if it was started on its own, or its placement if it is
	 * placed once as a Linked Questline. Placed more than once, the tag doesn't say which, so this logs a Warning and returns an
	 * invalid tag. Any other tag comes back unchanged.
	 */
	FGameplayTag ResolvePlacedQuestline(FGameplayTag QuestTag) const;

	/**
	 * Adds (or removes) a state-leaf fact at the canonical perspective AND every AssetScopedAliasTag the
	 * instance carries, so direct WorldState->HasFact queries from any perspective find the fact. Mirrors
	 * the multichannel publish model the bus uses for events - facts and events both ride every
	 * perspective so consumers don't need to alias-walk at every read site.
	 *
	 * InputTag is canonicalized internally for safety; callers may pass any-perspective form. State-fact
	 * tags for every alias perspective are pre-registered by FSimpleQuest::RegisterCompiledQuestTags (the
	 * compile-time CompiledQuestTags list carries both contextual and alias FNames), so RequestGameplayTag
	 * resolves cleanly at each perspective.
	 *
	 * Add/Remove must stay symmetric - each Add bumps the ref-count by N (1 + alias count); the paired
	 * Remove decrements by N. The boolean idempotency guards in SetQuest* check canonical to prevent
	 * double-bumps under cascade convergence - they don't need per-perspective awareness because canonical
	 * is the source-of-truth for "is this state already set". Remove checks canonical itself: a placement
	 * that doesn't have the fact leaves the shared tags alone, because what they count is another's.
	 */
	void AddStateFactAcrossPerspectives(FGameplayTag InputTag, EQuestStateLeaf Leaf);
	void RemoveStateFactAcrossPerspectives(FGameplayTag InputTag, EQuestStateLeaf Leaf);
	
	/**
	 * Sets the append-only Started anchor for a node the first time it goes Live. Unlike the transient Live fact
	 * (re-derived away when a container's last active child finishes), this is never removed - it is the past-tense
	 * record catch-up reconstructs a node's Started/Activated from once Live has cleared and the node never itself
	 * resolved. Idempotent: written once, so the ref-count stays boolean. Called from every Live-add site.
	 */
	void MarkQuestStarted(FGameplayTag QuestTag);
	
	/**
	 * Writes the per-run resettable mirror - the MakeNodePathFact tag pin-wired prereqs carry - across the canonical
	 * tag and every AssetScopedAlias, matching AddStateFactAcrossPerspectives' multi-perspective fan. Called on
	 * resolution for resettable-replay-scoped nodes only; the resolution registry stays the permanent record. A
	 * None PathIdentity is a no-op (non-path resolutions don't project a mirror). The originating event identity is
	 * recorded against each written mirror tag so a node woken by the fact can recover which resolution wrote it.
	 */
	void AddPathFactAcrossPerspectives(FGameplayTag InputTag, FName PathIdentity, const FOriginatingEventID& OriginatingEventID);
	
	/**
	 * Clears the per-run path mirror (the MakeNodePathFact tag) across the canonical tag and every AssetScopedAlias -
	 * the ClearFact (count-agnostic) twin of AddPathFactAcrossPerspectives, used by the resettable-replay reset. The
	 * resolution registry is never touched; only this clearable projection.
	 */
	void ClearPathFactAcrossPerspectives(FGameplayTag InputTag, FName PathIdentity);

	/**
	 * Idempotent registration of a node Instance under its ContextualTag key in LoadedNodeInstances. The map holds
	 * one entry per placement - a node's ContextualTag resolves to exactly one runtime instance (strict 1:1).
	 * Centralizing the Add keeps that invariant in one place; lookup and dedupe-by-pointer sites rely on it.
	 *
	 * Behavior:
	 *   - Key unmapped: stores Instance under Key.
	 *   - Key already mapped to the SAME Instance: no-op - a benign idempotent re-register.
	 *   - Key already mapped to a DIFFERENT Instance: logs Warning and SKIPS the write. A collision here indicates
	 *     a broken invariant - ContextualTags are constructed at compile time to be unique per placement, so
	 *     surfacing the violation is preferable to a silent overwrite.
	 */
	void RegisterLoadedNodeInstance(FName Key, const UQuestNodeBase* Instance);
		
	/**
	 * Pushes all per-perspective state-subsystem registrations for one node - its canonical tag plus every alias. Per
	 * perspective: KnownQuests, alias mapping (when not the canonical), container classification, display data, and ordering
	 * keys. Centralizes the registration bundle so the invariant "every perspective gets the full bookkeeping" lives in one
	 * place.
	 *
	 * Takes the tags as arguments rather than reading them off the node. Registration resolves a node's tags from the compiled
	 * keys and writes them onto the node; DescribeQuestlineGraph resolves the same keys and writes nothing onto the node, which
	 * may belong to a questline that is running in another game instance (in PIE, the server's runs the very same objects).
	 *
	 * Called by RegisterQuestlineGraph during instance registration and by DescribeQuestlineGraph. Idempotent across the
	 * underlying registrations: multiple placements of the same sub-questline share a class-channel AssetScopedAliasTag, so
	 * each placement registers it - re-registering an already-known tag / alias mapping / container classification /
	 * display-data record is a no-op or harmless overwrite.
	 */
	void RegisterAllNodePerspectives(const UQuestNodeBase& Node, FGameplayTag Canonical, TConstArrayView<FGameplayTag> AliasTags) const;

	/**
	 * Writes a questline asset's own display record under its identity tag. The nodes' records come from
	 * RegisterAllNodePerspectives; the asset carries its own DisplayName, Description, and DisplayData, which need their own
	 * write. Shared by RegisterQuestlineGraph and DescribeQuestlineGraph.
	 */
	void RegisterQuestlineAssetDisplay(const UQuestlineGraph& Graph) const;

	UPROPERTY()
	TObjectPtr<USignalSubsystem> QuestSignalSubsystem;
	UPROPERTY()
	TObjectPtr<UWorldStateSubsystem> WorldState;
	UPROPERTY()
	TObjectPtr<UQuestStateSubsystem> QuestStateSubsystem;

	/**
	 * Async-load a soft asset reference with weak-bound completion callback. Hot path (already-loaded
	 * asset; SoftPtr.Get() non-null) calls OnComplete synchronously on the same frame. Cold path
	 * schedules an async load via FStreamableManager and invokes OnComplete on load completion. Null
	 * SoftPtr fires OnComplete synchronously with nullptr so the contract is uniform regardless of input.
	 *
	 * WeakBindContext is the UObject the callback is weakly bound to - if it tears down mid-load,
	 * OnComplete becomes a no-op rather than a use-after-free - typically `this` when called from a
	 * UObject method.
	 *
	 * Post-load nullptr is tolerated (load failure, deleted-but-still-referenced asset); OnComplete
	 * receives the result either way and is responsible for any null check.
	 */
	template<CSoftLoadable TAsset>
	static void AsyncLoadAndActivate(UObject* WeakBindContext, const TSoftObjectPtr<TAsset>& SoftPtr, TFunction<void(TAsset*)> OnComplete)
	{
		if (SoftPtr.IsNull())
		{
			if (OnComplete) OnComplete(nullptr);
			return;
		}
		if (TAsset* HotResult = SoftPtr.Get())
		{
			if (OnComplete) OnComplete(HotResult);
			return;
		}
		FStreamableManager& Streamable = UAssetManager::GetStreamableManager();
		const TSoftObjectPtr<TAsset> SoftCapture = SoftPtr;
		Streamable.RequestAsyncLoad(
			SoftPtr.ToSoftObjectPath(),
			FStreamableDelegate::CreateWeakLambda(WeakBindContext,
				[SoftCapture, OnCompleteCapture = MoveTemp(OnComplete)]()
				{
					if (OnCompleteCapture) OnCompleteCapture(SoftCapture.Get());
				}));
	}

	/**
	 * TSoftClassPtr counterpart of AsyncLoadAndActivate. Same hot/cold path split; OnComplete receives
	 * the resolved UClass* (nullptr-tolerant on load failure). Asset-typed return is replaced with
	 * UClass*; the caller can cast back to TSubclassOf<TClass> if needed.
	 */
	template<CSoftLoadable TClass>
	static void AsyncLoadAndActivateClass(UObject* WeakBindContext, const TSoftClassPtr<TClass>& SoftClassPtr, TFunction<void(UClass*)> OnComplete)
	{
		if (SoftClassPtr.IsNull())
		{
			if (OnComplete) OnComplete(nullptr);
			return;
		}
		if (UClass* HotResult = SoftClassPtr.Get())
		{
			if (OnComplete) OnComplete(HotResult);
			return;
		}
		FStreamableManager& Streamable = UAssetManager::GetStreamableManager();
		const TSoftClassPtr<TClass> SoftCapture = SoftClassPtr;
		Streamable.RequestAsyncLoad(
			SoftClassPtr.ToSoftObjectPath(),
			FStreamableDelegate::CreateWeakLambda(WeakBindContext,
				[SoftCapture, OnCompleteCapture = MoveTemp(OnComplete)]()
				{
					if (OnCompleteCapture) OnCompleteCapture(SoftCapture.Get());
				}));
	}

	/**
	 * Assembles an outbound FQuestEventPayload from a node instance for publish sites that emit an
	 * FQuestEventBase-derived event. Sources:
	 *  - NodeInfo: copied from the node (compile-time identity + display metadata).
	 *  - CompletionTrigger: from the InCompletionTrigger argument. Default-constructed for non-completion
	 *     publishes (activation, progress, lifecycle); populated by callers emitting completion-flavored events.
	 *  - FQuestContextBase fields (Instigator / CustomData / OriginTag / OriginChain / OriginatingEventID):
	 *     forwarded from this game's record of the Step: Pending (pre-Live and Started phases) or Received
	 *     (post-Started phases, after Pending is cleared at the head of UQuestStep::ActivateInternal).
	 *     See the buffer-selection comment in the cpp for details.
	 *
	 * No broadcast / no external hook - the function is a pure read from node state. CustomData / typed config
	 * extension flows in via the WRITE-INTO surfaces (BP-callable Params, request-event payloads); this helper
	 * reads it back out on the publisher side.
	 */
	FQuestEventPayload AssembleEventContext(const UQuestNodeBase* Node, const FQuestObjectiveTriggerContext& InCompletionTrigger) const;
	
	/**
	 * Wires the framework trigger→objective bridge for a live Step: subscribes the Step's tag to FQuestTriggerFiredEvent
	 * (routing to CheckQuestObjectives) and registers any target-class filters against the global trigger channel. Shared
	 * by the normal start path (HandleOnNodeStarted) and save restore (RestoreQuestlineGraph), so a restored objective
	 * receives trigger fires exactly as a freshly-started one does.
	 */
	void WireStepTriggerSubscriptions(const UQuestStep* Step);
	
	/**
	 * Undoes WireStepTriggerSubscriptions for one Step: drops its trigger subscription and every target-class filter it
	 * registered. One implementation for every site that ends a Step's live phase (graph resolution, external resolve,
	 * deactivation, a run's teardown), because the class filters used to be added on every activation and removed by none,
	 * so a Step that ran twice forwarded each matching trigger twice.
	 */
	void UnwireStepTriggerSubscriptions(FGameplayTag StepTag);

	/** What one run teardown did, for its summary log line and for tests. */
	struct FQuestRunTeardownTally
	{
		int32 EndedLifecycles = 0;     // quests ended as RunEnded, a Quest with nothing inside it running yet included (publish mode only)
		int32 ReleasedObjectives = 0;  // Steps that held an objective
		int32 DisarmedNodes = 0;       // nodes armed on a prerequisite
		int32 DroppedParked = 0;       // parked activations aimed at the run
		int32 DroppedHolds = 0;
		int32 ClearedFacts = 0;        // leftover Blocked / Deactivated facts removed (publish mode only)
	};

	/**
	 * The one teardown behind End Questline Run, a snapshot being applied, and a new game. Instances are the run's
	 * registered node instances; IdentityTags are the questline identities they belong to. bPublish selects the mode: true
	 * ends every active lifecycle as a RunEnded deactivation that observers hear, then clears what it leaves behind; false
	 * (a snapshot is about to replace the facts wholesale) touches no fact and publishes nothing. Both modes release
	 * objectives (their deactivation hook fires), disarm every armed node, and drop the run's parked activations and holds.
	 */
	FQuestRunTeardownTally TearDownRun(const TArray<const UQuestNodeBase*>& Instances, const TArray<FGameplayTag>& IdentityTags, bool bPublish);

	/**
	 * The part of a teardown that ends things, shared by TearDownRun and Resolve Quest: drops parked activations, ends every active
	 * lifecycle innermost first, and has each node end its own part. Nothing it is ending can start, or complete the Quest around it,
	 * until it returns. The facts it leaves behind are the caller's business.
	 */
	void EndLifecycles(const TArray<const UQuestNodeBase*>& Instances, const TArray<FGameplayTag>& IdentityTags, bool bPublish, FQuestRunTeardownTally& Tally);

	/** Notes on a placement's record that it is starting a run. Returns the new StartsAndEndingsSoFar, which the start keeps as its Since. */
	int32 NoteStarted(const UQuestNodeBase& Node);

	/** Notes that something is ending this quest from outside, on its record or in QuestlineEndedAt. Returns the new StartsAndEndingsSoFar. */
	int32 NoteEnded(FGameplayTag QuestTag);

	/**
	 * Whether the run this node is in has ended since StartsAndEndingsSoFar was at Since. A new game or a load ends every run, so either counts.
	 * For a questline that was started on its own, which has no node, pass a null Node and the questline's tag.
	 */
	bool RunEndedSince(int32 Since, const UQuestNodeBase* Node, FGameplayTag QuestlineTag = FGameplayTag()) const;

	/**
	 * Whether activating this node is over at once, as it is for a reward or a fact. A Step or a Quest starts and goes on, and a
	 * Prerequisite Gate that isn't open waits. Those must not happen in a run that is over, because nothing would ever end them.
	 */
	bool FinishesAtOnce(const UQuestNodeBase& Node) const;

	/** A questline's own node instances, leaving out any that another questline registered first. */
	TArray<const UQuestNodeBase*> GatherRegisteredNodes(const UQuestlineGraph* Graph) const;

	/** Every node inside a Quest or a Linked Questline, at any depth, utility nodes included. The Quest itself isn't one of them. */
	TArray<const UQuestNodeBase*> GatherNodesInside(FGameplayTag ContainerTag) const;

	/** The same for any tag: a Quest's contents, everything in a questline that was started on its own, or nothing for a Step. */
	TArray<const UQuestNodeBase*> GatherEverythingInside(FGameplayTag QuestTag) const;

	/** What a block or an unblock on this tag reaches: the tag itself, then every Step and Quest inside it if bInnerGraphs is set. */
	TArray<FGameplayTag> GatherBlockTargets(FGameplayTag QuestTag, bool bInnerGraphs) const;

	/**
	 * Ends an active quest: interrupts its objective, clears its state, writes Deactivated, publishes FQuestDeactivatedEvent, and then does
	 * what its Deactivated output is wired to. SetQuestDeactivated checks whether the quest is active first. EndLifecycles also uses this
	 * for a Quest whose content has ended. Since is StartsAndEndingsSoFar from when the deactivation began.
	 */
	void MarkQuestDeactivated(FGameplayTag QuestTag, EDeactivationSource Source, const FQuestEventPayload& Context, int32 Since,
		bool bEndsInside = false, bool bWiresDecide = false);

	/** Bound to UQuestStateSubsystem's snapshot delegates in Initialize. */
	void HandleSnapshotApplying();
	void HandleSnapshotApplied();

	/** Has every prerequisite rule check whether it is still met, after a change that published no event for it. */
	void RecheckPrerequisiteRules();
	FDelegateHandle SnapshotApplyingHandle;
	FDelegateHandle SnapshotAppliedHandle;
	
	/**
	 * This and the other HandleOnNode functions are what a node reports. A node calls them on the quest manager of the game its
	 * FQuestNodeCall names, so when two games in one process share a questline's compiled nodes, each game hears about its own runs.
	 */
	void HandleOnNodeCompleted(const UQuestNodeBase* Node, FGameplayTag OutcomeTag, FName PathIdentity);
	void HandleOnNodeProgress(const UQuestStep* Step, FQuestObjectiveTriggerContext ProgressData);

	/** A Step passes on its live objective's refusal. Publishes FQuestTriggerResponseEvent(Refused) on the Step's tag channel. */
	void HandleOnNodeRefused(const UQuestStep* Step, FGameplayTag RefusalReason, FQuestObjectiveTriggerContext TriggerContext);

	/**
	 * A Step passes on its live objective's manual trigger deactivation. Publishes FQuestTriggerDeactivatedEvent(Manual). The Completed
	 * and Interrupted ones are published next to FQuestEndedEvent and FQuestDeactivatedEvent, not here.
	 */
	void HandleOnNodeTriggerDeactivation(const UQuestStep* Step, FGameplayTag OutcomeTag, FQuestObjectiveTriggerContext FinalContext);

	/**
	 * A Step passes on its live objective's per-actor satisfaction signal. Publishes FQuestTriggerSatisfiedEvent on the Step's tag
	 * channel for Trigger Components to filter and react to.
	 */
	void HandleOnNodeTriggerSatisfied(const UQuestStep* Step, FQuestObjectiveTriggerContext Context);
	void HandleOnNodeStarted(const UQuestNodeBase* Node, FGameplayTag InContextualTag);

	/**
	 * A node calls this every time an activation attempt reaches it and does not advance it - on the first arrival when a
	 * prerequisite is unmet, and again on each wake-and-re-check that still fails. The manager records the attempt; the
	 * node does not write state itself.
	 *
	 * The attempt leaves no other trace, because the node's own state is unchanged - which is what being refused means.
	 * Without this, a surface asking "did something just try to advance this and fail?" has nothing to read.
	 */
	void HandleOnNodeActivationRefused(const UQuestNodeBase* Node, FGameplayTag InContextualTag);
	
	/**
	 * Records a published progress refusal into the state subsystem's refusal history. Subscribed rather than called at
	 * each publish site because UQuestTriggerComponent publishes one of these too, and components do not write state -
	 * listening keeps the manager the only writer and covers any future publisher without another edit.
	 */
	void HandleProgressRefusedForRecord(FGameplayTag Channel, const FQuestProgressRefusedEvent& Event);

	/**
	 * Records a refused give into the same refusal history as a refused interaction. Separate handler rather than a shared
	 * template because the two payload types differ and a template over two call sites reads worse than the duplication.
	 */
	void HandleGiveBlockedForRecord(FGameplayTag Channel, const FQuestGiveBlockedEvent& Event);
	
	/** A utility node calls this when its work is done. Activates what the node leads to; the node itself gets no lifecycle facts. */
	void HandleOnNodeForwardActivated(const UQuestNodeBase* Node);
	
	void HandleGiveQuestEvent(FGameplayTag Channel, const FQuestGivenEvent& Event);
	void HandleGiverRegisteredEvent(FGameplayTag Channel, const FQuestGiverRegisteredEvent& Event);
	void HandleNodeDeactivationRequest(FGameplayTag Channel, const FQuestDeactivateRequestEvent& Event);
	void HandleActivationRequest(FGameplayTag Channel, const FQuestActivationRequestEvent& Event);
	void HandleBlockRequest(FGameplayTag Channel, const FQuestBlockRequestEvent& Event);
	void HandleClearBlockRequest(FGameplayTag Channel, const FQuestClearBlockRequestEvent& Event);
	void HandleResolveRequest(FGameplayTag Channel, const FQuestResolveRequestEvent& Event);
	void HandleQuestlineStartRequest(FGameplayTag Channel, const FQuestlineStartRequestEvent& Event);
	
	FDelegateHandle GivenDelegateHandle;
	FDelegateHandle GiverRegisteredDelegateHandle;
	FDelegateHandle DeactivateEventDelegateHandle;
	FDelegateHandle ActivationRequestDelegateHandle;
	FDelegateHandle BlockRequestDelegateHandle;
	FDelegateHandle ClearBlockRequestDelegateHandle;
	FDelegateHandle ResolveRequestDelegateHandle;
	FDelegateHandle QuestlineStartRequestDelegateHandle;
	FDelegateHandle ProgressRefusedRecordHandle;
	FDelegateHandle GiveBlockedRecordHandle;

	TMap<FGameplayTag, FDelegateHandle> LiveStepTriggerHandles;

	void SetQuestLive(FGameplayTag QuestTag);

	/**
	 * Soft paths of questline graphs currently inside an ActivateQuestlineGraph cascade. Guards against
	 * cycles where a graph's activation reaches a Start Questline node targeting the same graph (direct
	 * self-reference) or a chain that returns to a graph already activating (A → B → A indirect). Set
	 * membership added on entry, removed on exit - non-cyclic nested activations (A's cascade activating
	 * a different graph B) push/pop cleanly. Re-entry while a graph's path is in the set means a cycle;
	 * the second activation logs and returns without re-running entry-tag firing.
	 */
	TSet<FSoftObjectPath> ActivatingGraphPaths;
	
	/**
	 * Recomputes a container's Live fact from its inner Step state. A container is Live whenever any inner Step, at any depth, is
	 * Live or waiting for its giver, and not Live otherwise. DeriveAllAncestorContainersForStep calls it for each container around
	 * a Step whenever one of those changes. Idempotent - checks current state and only mutates the WorldState fact when the
	 * derivation result differs.
	 */
	void DeriveContainerLive(FGameplayTag ContainerTag);

	/**
	 * Recomputes a questline ASSET identity's Live fact (and its Started anchor on the rising edge) from whatever holds
	 * that asset's content live, the way DeriveContainerLive does for a container node. An asset identity is not a node:
	 * no ancestor walk reaches it, it carries no alias from the placements that embed it, and the only direct write it
	 * ever received was at ActivateQuestlineGraph - so an embedded questline's identity used to show Completed without
	 * ever having shown Started or Live.
	 *
	 * Scope is the STANDALONE case only - a graph activated directly, which has no placement to speak for it. An
	 * embedded questline's identity is written by each placement through AddStateFactAcrossPerspectives instead, so
	 * its count equals the number of live placements the way its inner Steps' alias counts already do. Deriving that
	 * case would flatten a count to a presence flag. Multi-Exit graphs are why the standalone case derives rather
	 * than clearing outright: one Exit resolving does not mean the questline stopped running.
	 */
	void DeriveGraphLive(const FGameplayTag& IdentityTag);

	/**
	 * Walks Step's ancestor wrappers and re-derives each one's Live fact. Covers both the Step's own
	 * compile-perspective ancestors (AncestorContainerTags) AND foreign-perspective ancestors derived
	 * from each AssetScopedAliasTag's parent prefix chain. The second walk is required because
	 * AuthoredGuid deduplication keeps only the canonical's compile data; outer-asset wrappers unique to a
	 * different compile (e.g. a LinkedQuestline wrapper in QL_Main that contextualizes QL_ActOne content
	 * where ActOne registered first) are absent from AncestorContainerTags and would never derive
	 * without alias-prefix fan-out. IsContainerTag bounds the walk to known wrappers - non-container
	 * prefix segments (asset roots, namespace prefixes) are skipped.
	 */
	void DeriveAllAncestorContainersForStep(const UQuestStep* Step);
	
	/** The facts of a completion: Completed, everything it replaces, and the path fact of a quest with Resettable Replay on. */
	void WriteCompleted(FGameplayTag QuestTag, const UQuestNodeBase* Node, FName PathIdentity, const FOriginatingEventID& OriginatingEventID);

	void SetQuestPendingGiver(FGameplayTag QuestTag);
	void ClearQuestPendingGiver(FGameplayTag QuestTag);

	/**
	 * Deactivates a quest that is active or waiting for its giver (MarkQuestDeactivated). One that isn't writes and publishes nothing, and
	 * only passes the deactivation on to what its Deactivated output deactivates. A run that is ending passes nothing on, because its
	 * teardown reaches every node of the run itself.
	 *
	 * A Quest or a questline is deactivated in one of two ways. By default its graph decides: what its Deactivated output deactivates is
	 * deactivated first, and the Quest is deactivated only if nothing inside it is Live after that. With bInnerGraphs, everything inside
	 * is ended first (EndEverythingInside) and no Deactivated output is followed. bInnerGraphs makes no difference for a Step.
	 */
	void SetQuestDeactivated(FGameplayTag QuestTag, EDeactivationSource Source, const FQuestEventPayload& Context = FQuestEventPayload(),
		bool bInnerGraphs = false);

	/**
	 * Per-cascade guard for the deactivation cascade. Deactivation forwards through inactive nodes, so the old
	 * "not active" early-out no longer stops a loop-back or fan-in from re-forwarding forever. Visited entries clear
	 * when the root SetQuestDeactivated call unwinds (depth returns to 0).
	 */
	TSet<FGameplayTag> DeactivationCascadeVisited;
	int32 DeactivationCascadeDepth = 0;

	void RegisterGiversFromAssetRegistry();	
	
	/**
	 * Quest tags for which at least one QuestGiverComponent Blueprint exists in the project. Populated once at Initialize
	 * from the asset registry. A node whose tag is in this set waits for a give event rather than activating immediately.
	 */
	TSet<FGameplayTag> RegisteredGiverQuestTags;
	
	TMultiMap<FGameplayTag, UClass*> ClassFilteredSteps;
	FDelegateHandle ClassBridgeHandle;

	void CheckClassObjectives(FGameplayTag Channel, const FInstancedStruct& RawEvent);
	
	/**
	 * Inverted index built at Initialize from each UQuestlineGraph asset's ListenerGroupTags AR metadata:
	 * GroupTag → SoftObjectPaths of every graph whose listeners subscribe to that tag. Drives the reachability-walked
	 * async-load: when RegisterQuestlineGraph runs for a graph, the graph's OutwardSetterGroupTags get matched against
	 * this index, and any listed listener-graph not yet loaded is async-loaded + registered (which in turn cascades
	 * through its own setters).
	 */
	TMap<FGameplayTag, TArray<FSoftObjectPath>> GraphsByListenerGroupTag;

	/**
	 * Cycle / deduplication guard for the reachability cascade. Marked at WarmReachableGraphs entry (before async dispatch)
	 * so recursive RegisterQuestlineGraph → WarmReachableGraphs chains can detect already-in-flight loads and skip.
	 * Tracks SoftObjectPaths rather than UQuestlineGraph* pointers so a graph counts as loaded the moment its load is
	 * scheduled, not just when it finishes - prevents N parallel async-loads for the same target during a fan-in.
	 */
	TSet<FSoftObjectPath> KnownLoadedGraphPaths;

	/**
	 * Pending-restore stash for a level-transition load: set by USimpleQuestBlueprintLibrary::ApplyQuestSnapshot before
	 * OpenLevel, consumed after the target level is up - RestoreQuestGraphs drains the graph list, and each
	 * RestoreQuestlineGraph drains the deferred-activation entries for its own nodes. GameInstance-persistent, so it
	 * survives the transition between applying the data and rebuilding the graphs.
	 */
	TArray<FSoftObjectPath> PendingRestoreGraphs;
	TMap<FGuid, FQuestObjectiveRuntimeContext> PendingDeferredActivations;
	TMap<FGuid, FSimpleQuestObjectiveSaveState> PendingObjectiveStates;

	/**
	 * Scans the asset registry for UQuestlineGraph assets and builds GraphsByListenerGroupTag from each asset's
	 * ListenerGroupTags AR metadata. Called once from Initialize (synchronously if AR is ready; via OnFilesLoaded
	 * delegate otherwise). Loads no assets itself - the index just maps tag → SoftObjectPath, and async-loading
	 * happens lazily during reachability walks triggered by RegisterQuestlineGraph. Replaces the previous
	 * AutoLoadListenerBearingGraphs which sync-loaded every listener-bearing graph at startup.
	 */
	void BuildListenerGroupIndex();

	/** Runs the asset-registry-backed startup passes once the registry is ready: the listener index, then the relation preload. */
	void OnAssetRegistryReady();

	/**
	 * Registers every alias and placement-identity relation the registry will need BEFORE the graph that owns it registers:
	 * a late observer that catches up ahead of registration - the restore path does, every time - otherwise sees the
	 * preloaded spellings as unrelated nodes and reconstructs one node several times. Reads CompiledNodeAliases and
	 * CompiledPlacementIdentities from UQuestlineGraph asset-registry tags. ROOT ASSETS ONLY - an asset that another asset
	 * places contributes nothing, because its own compile never runs in that session and its pairs would name spellings
	 * that are themselves aliases in the compile that does.
	 */
	void PreloadCompiledRelations();

	/**
	 * Walks a just-registered graph's OutwardSetterGroupTags, looks up matching listener-graphs in the global
	 * GraphsByListenerGroupTag index, and async-loads + registers any that aren't already loaded. Cascades
	 * recursively as each newly-loaded graph's own setters identify further reachable listener graphs.
	 * KnownLoadedGraphPaths prevents cycles and parallel-fan-in over-loads.
	 */
	void WarmReachableGraphs(UQuestlineGraph* Graph);
	

	/*------------------------------------------------------------------------------------------------------------------
	 * Listening on behalf of nodes
	 *
	 * A compiled node is shared by every game that has its questline loaded, so a node that subscribed to the bus itself could only
	 * ever hear one of them. Each game's manager subscribes on its own bus instead and binds the node to the subscription, so one
	 * manager listens for all of its nodes and every call says which node it is for. Every node bound here is in
	 * LoadedNodeInstances, which keeps it alive for as long as this manager is.
	 *----------------------------------------------------------------------------------------------------------------*/

	/** What this game listens to for each node that waits on its prerequisite before it starts. A node waits while it is in here. */
	TMap<const UQuestNodeBase*, TMap<FGameplayTag, FPrereqLeafSubscription::FPrereqLeafHandles>> PrerequisiteWaitHandles;

	/** What this game listens to for each Prerequisite Rule, from the time the rule's questline is registered. */
	TMap<const UQuestPrereqRuleNode*, TMap<FGameplayTag, FPrereqLeafSubscription::FPrereqLeafHandles>> PrerequisiteRuleHandles;

	struct FActivationGroupListening
	{
		FGameplayTag GroupTag;
		FDelegateHandle Handle;
	};

	/** This game's subscription to the group of each Activation Group listener, from the time its questline is registered. */
	TMap<const UActivationGroupListenerNode*, FActivationGroupListening> ActivationGroupListening;

	/**
	 * Listens for everything Node's prerequisite reads, in place of whatever it was listening to for Node, and calls Node's
	 * TryActivateDeferred when any of it changes. It hears a fact being removed only if bAlsoWhenAFactIsRemoved, which is what meets
	 * NOT(fact). UQuestNodeBase::DeferActivation asks for this.
	 */
	void ListenForPrerequisite(const UQuestNodeBase* Node, bool bAlsoWhenAFactIsRemoved);

	/** Stops listening for Node's prerequisite. Returns how many channels it was listening on: zero if this game wasn't waiting on Node. */
	int32 StopListeningForPrerequisite(const UQuestNodeBase* Node);

	/**
	 * True while this game waits on Node's prerequisite before it starts Node. Reliable for content AND utility nodes: a Prerequisite
	 * Gate waits with an invalid contextual tag, so this - not the tag - is what a save goes by to find a node it must arm again on load.
	 */
	bool IsAwaitingPrerequisite(const UQuestNodeBase* Node) const;

	void OnAwaitedFactAdded(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event, const UQuestNodeBase* Node);
	void OnAwaitedFactRemoved(FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event, const UQuestNodeBase* Node);
	void OnAwaitedResolutionRecorded(FGameplayTag Channel, const FQuestResolutionRecordedEvent& Event, const UQuestNodeBase* Node);
	void OnAwaitedEntryRecorded(FGameplayTag Channel, const FQuestEntryRecordedEvent& Event, const UQuestNodeBase* Node);

	/**
	 * Listens for everything Checks reads, for as long as this manager lives, and has Rule check again in this game when any of it
	 * changes. It hears a fact being removed as well as added. UQuestPrereqRuleNode::OnRegisteredWithManager asks for this.
	 */
	void ListenForRule(const UQuestPrereqRuleNode* Rule, const FPrerequisiteExpression& Checks);
	void OnRuleFactAdded(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event, const UQuestPrereqRuleNode* Rule);
	void OnRuleFactRemoved(FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event, const UQuestPrereqRuleNode* Rule);
	void OnRuleResolutionRecorded(FGameplayTag Channel, const FQuestResolutionRecordedEvent& Event, const UQuestPrereqRuleNode* Rule);
	void OnRuleEntryRecorded(FGameplayTag Channel, const FQuestEntryRecordedEvent& Event, const UQuestPrereqRuleNode* Rule);

	/**
	 * Listens for GroupTag being triggered in this game, for as long as this manager lives, and passes each activation on to what
	 * Listener leads to. UActivationGroupListenerNode::OnRegisteredWithManager asks for this.
	 */
	void ListenForActivationGroup(const UActivationGroupListenerNode* Listener, FGameplayTag GroupTag);
	void OnActivationGroupTriggered(FGameplayTag Channel, const FQuestActivationGroupTriggeredEvent& Event, const UActivationGroupListenerNode* Listener);

	/**
	 * Listens to what Objective reports, which Step has just created in this game. Its completion goes to Step with this game's call.
	 * Its progress, a trigger it refused, a trigger it is done with, and a trigger it counted go to this manager's own handlers. This
	 * manager also answers the objective's progress gate. Nothing is stored for it: each binding lapses with this manager or with
	 * Step. UQuestStep::InstantiateLiveObjective asks for this.
	 */
	void ListenToObjective(const UQuestStep* Step, UQuestObjective* Objective);

	/** Stops listening to what Objective reports. Still answers its progress gate. UQuestStep::ReleaseLiveObjective asks for this. */
	void StopListeningToObjective(UQuestObjective* Objective);


	/*------------------------------------------------------------------------------------------------------------------
	 * Deferred Completion
	 *----------------------------------------------------------------------------------------------------------------*/

	/** Completions waiting for their quest's prerequisites, by quest tag. A property, so what a caller passed isn't garbage collected. */
	UPROPERTY(Transient)
	TMap<FGameplayTag, FQuestDeferredCompletion> DeferredCompletions;

	// Subscription handles for deferred completion prerequisite monitoring
	TMap<FGameplayTag, TMap<FGameplayTag, FPrereqLeafSubscription::FPrereqLeafHandles>> DeferredCompletionPrereqHandles;

	/**
	 * Outcomes from Resolve Quest for quests that nothing has activated yet, by quest tag. The next activation that gets through to the
	 * quest uses it up. An active quest's outcome is never here: it has completed, or it waits in DeferredCompletions.
	 */
	UPROPERTY(Transient)
	TMap<FGameplayTag, FQuestDeferredCompletion> StoredOutcomes;

	/** Keeps a completion until nothing holds it back. QuestTag can also be a questline that was started on its own, which has no node. */
	void DeferChainToNextNodes(FGameplayTag QuestTag, const FQuestDeferredCompletion& Completion);

	/**
	 * For a Quest or a questline whose exit was just reached: if it is Blocked, keeps the completion until the block is cleared and
	 * returns true. What reached the exit has finished and won't reach it again, so refusing here would leave the Quest stuck.
	 */
	bool HoldExitWhileBlocked(FGameplayTag QuestTag, FGameplayTag OutcomeTag, const FQuestObjectiveActivationParams& Forward);

	/**
	 * Completes a quest that nothing holds back any more, then runs what the outcome is wired to. The questline that a Linked Questline
	 * places completes with it, and first. Since is the same as FollowWire's.
	 */
	void CompleteNow(FGameplayTag QuestTag, const FQuestDeferredCompletion& Completion, int32 Since);

	/** Forgets a held completion and stops listening for its prerequisites. Does nothing when the quest holds none. */
	void DropDeferredCompletion(FGameplayTag StepTag);
	void OnDeferredCompletionPrereqAdded(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event);
	void OnDeferredCompletionPrereqRemoved(FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event);
	void OnDeferredCompletionPrereqResolutionRecorded(FGameplayTag Channel, const FQuestResolutionRecordedEvent& Event);
	void OnDeferredCompletionPrereqEntryRecorded(FGameplayTag Channel, const FQuestEntryRecordedEvent& Event);
	void TryFireDeferredCompletion(FGameplayTag QuestTag);

	/** Shared body for all OnDeferredCompletionPrereq*** handlers: try every deferred completion. */
	void TryFireAllDeferredCompletions();

	/**
	 * Why a completion has to wait right now, or nullptr if nothing holds it. Any quest's waits while the quest is Blocked. A Step's
	 * also waits while its prerequisites are unmet or held for advancement. A Quest's prerequisites count only until it starts.
	 * HandleOnNodeCompleted and ResolveActiveQuest ask before anything is written, and TryFireDeferredCompletion asks again on every
	 * wake, so they can never disagree about what holds a completion.
	 */
	const TCHAR* GetCompletionHoldReason(FGameplayTag QuestTag) const;

	/** The part of GetCompletionHoldReason that is about prerequisites, whether or not they matter to the quest right now. */
	const TCHAR* GetPrerequisiteHoldReason(const UQuestNodeBase& Node) const;

	/** Whether a quest is active: offered or started, and not finished since. A Quest counts even while nothing inside it is running. */
	bool HasUnfinishedRun(FGameplayTag QuestTag) const;

	/** Whether a quest that isn't active has finished. With Resettable Replay on, one that was reset by what it is in hasn't. */
	bool HasFinished(FGameplayTag QuestTag) const;

	/**
	 * Resolve Quest on a Step, a Quest, or a questline that is active. Unmet prerequisites hold the completion until they're met, unless
	 * it is forced through. HandleResolveRequest has already refused it for a Blocked quest.
	 */
	void ResolveActiveQuest(FGameplayTag QuestTag, const FQuestDeferredCompletion& Completion);

	/** Force Forward Activation on a quest that nothing has activated: activates it now, and it completes without starting. */
	void ActivateAndComplete(FGameplayTag QuestTag, const FQuestDeferredCompletion& Completion);

	/** Completes a quest that just became active with the outcome stored for it, now or once nothing holds that back. */
	void UseStoredOutcome(const UQuestNodeBase* Node);

	/** Puts one activation of a quest in its history. ENTRY RECORDED is the caller's to publish. */
	void RecordArrival(const UQuestNodeBase& Node, const FQuestObjectiveRuntimeContext& Arrival, double EntryTime);

	/**
	 * Completes a quest on behalf of a caller outside the graph, then runs what the outcome is wired to. A Step's objective is
	 * interrupted first. Everything inside a Quest or a questline is ended first. If forced, what comes next goes through a hold.
	 */
	void CompleteFromOutside(FGameplayTag QuestTag, FGameplayTag OutcomeTag, const FQuestObjectiveActivationParams& CallerParams, bool bForced);

	/** Ends everything inside a Quest or a questline that is about to complete, innermost first. The Quest itself publishes nothing here. */
	void EndEverythingInside(FGameplayTag QuestTag);

	/** A new identity for the completion that is about to run, so everything it reaches can tell it from any other. */
	FOriginatingEventID MintCascadeEventID(const UQuestNodeBase* Node) const;

	
	/*------------------------------------------------------------------------------------------------------------------
	 * Enablement Watches: where a quest's prerequisites stand, and whether a give would succeed.
	 *
	 * Every offered quest has an entry, and so does every running Step that has prerequisites. The entry subscribes to each
	 * prereq leaf on both Added AND Removed events. ReevaluateEnablementWatch is the only publisher of three events:
	 *   - FQuestPrereqStatusFlippedEvent, when the prerequisites as a whole become met or stop being met.
	 *   - FQuestEnabledEvent and FQuestDisabledEvent, for an offer only. An offer is Enabled while its prerequisites are met and
	 *     it isn't Blocked, so HandleBlockRequest and HandleClearBlockRequest re-check it when the block changes.
	 *
	 * A held completion subscribes to the same leaves later than its Step's entry did (DeferChainToNextNodes), which is why
	 * subscribers hear a flip before the FQuestEndedEvent it releases.
	 *
	 * An entry is made when the quest is offered or the Step starts, and rebuilt by RestoreQuestlineGraph after a load. It is
	 * cleared when the quest is given (a given Step gets a new one as it starts), when it ends, and at Deinitialize.
	 *----------------------------------------------------------------------------------------------------------------*/

	struct FEnablementWatch
	{
		FName NodeTagName;
		bool bLastKnownSatisfied = false;
		bool bLastKnownEnabled = false;
	};

	TMap<FGameplayTag, FEnablementWatch> EnablementWatches;
	TMap<FGameplayTag, TMap<FGameplayTag, FPrereqLeafSubscription::FPrereqLeafHandles>> EnablementWatchHandles;

	/**
	 * Per-quest map of "the giver actor that initiated the most-recent successful give". Populated in
	 * HandleGiveQuestEvent right before ActivateNodeByTag, consumed in HandleOnNodeStarted to populate the
	 * GiverActor field on FQuestStartedEvent. Cleared on consumption so a subsequent non-giver activation
	 * doesn't inherit a stale entry.
	 */
	TMap<FGameplayTag, TWeakObjectPtr<AActor>> RecentGiverActors;

	/**
	 * Completes a Quest whose exit something inside it has reached, through ChainToNextNodes, so everything a completion does happens. If
	 * the Quest is Blocked, it completes once the block is cleared. If its instance isn't loaded, only its facts and its history are written.
	 *
	 * OriginatingEventID is the completion that led to the exit. A Quest that it reaches by two routes completes once.
	 */
	void FireWrapperBoundaryCompletion(const UQuestNodeBase* WrapperNode, FGameplayTag WrapperTag, FGameplayTag OutcomeTag, const FOriginatingEventID& OriginatingEventID, const FQuestObjectiveActivationParams& InheritedForward);

	/**
	 * Completes a questline: adds to its history, writes its Completed fact, and grants its rewards. OutcomeTag is what the questline
	 * resolves WITH: its Exit's authored outcome, which can differ from the one that led to that Exit, or the outcome Resolve Quest was
	 * given. Publishes FQuestEndedEvent only for a questline that was started on its own. One that is placed as a Linked Questline is
	 * announced by that node.
	 */
	void CompleteQuestline(FGameplayTag QuestlineTag, FGameplayTag OutcomeTag, EQuestResolutionSource Source, const FQuestObjectiveActivationParams& CompleterContext);


	/*------------------------------------------------------------------------------------------------------------------
	 * The to-do list. See FQuestToDo for what it is for, and QuestManagerToDo.cpp for what each kind of item does.
	 *----------------------------------------------------------------------------------------------------------------*/

	/** What is still to come of everything under way, the next item last. Empty whenever no event is being published. */
	UPROPERTY(Transient)
	TArray<FQuestToDo> ToDo;

	/** The item whose stage is running, or INDEX_NONE. */
	int32 RunningToDo = INDEX_NONE;

	/** Starts of questlines that are still being loaded. */
	UPROPERTY(Transient)
	TMap<int32, FQuestToDo> LoadingQuestlines;

	int32 LastLoadId = 0;

	/** What a load brought back of all this. It moves to ToDo once the questlines it is about have been restored. */
	UPROPERTY(Transient)
	FQuestToDoList PendingToDo;

	/** Questlines that RestorePendingGraphs is still loading. */
	TArray<FSoftObjectPath> GraphsBeingRestored;

	/** The nodes of a questline that is being restored right now which haven't had their turn. */
	UPROPERTY(Transient)
	TSet<TObjectPtr<const UQuestNodeBase>> NodesToRestore;

	/** True for a node that came with a load and hasn't been restored yet, so what the save said about it still goes. */
	bool IsWaitingForRestore(const UQuestNodeBase* Node) const;

	/** Adds everything that is still to come to a save, and what no fact says about each node. */
	void CaptureToDo(FQuestToDoList& Out) const;
	FQuestToDoNodeState DescribeNode(const UQuestNodeBase* Node) const;

	/** Takes back what a save says about a node, and returns it. */
	FQuestToDoNodeState TakeSavedState(const UQuestNodeBase* Node);

	/** Carries on with PendingToDo if nothing it needs is still to be restored. */
	void CarryOnIfRestored();

	/** Finds the nodes that a saved item names. False if one of them isn't in the game any more. */
	bool FindNodesOf(FQuestToDo& Item, const TMap<FGuid, FName>& KeysByGuid) const;

	void WakeRestored(const UQuestNodeBase* Node, int32 Since);
	void UseRestoredOutcome(const UQuestNodeBase* Node, FGameplayTag QuestTag);

	/** Puts these on the list and does them, in order, before it returns. */
	void WorkThrough(const TArray<FQuestToDo>& Items);

	/** Does what is on the list until only this many items remain. */
	void WorkDownTo(int32 Remaining);

	/** From inside a stage: adds these to the list, to be done in order before the rest of the item that is running. */
	void DoNext(const TArray<FQuestToDo>& Items);

	/** Does one stage of an item. Returns false once the item has nothing left to do. */
	bool DoStage(const FQuestToDo& Item);

	/** Whether an item of this kind is on the list for a node. */
	bool HasToDo(const UQuestNodeBase* Node, EQuestToDoKind Kind) const;

	/**
	 * Whether a quest has ended since StartsAndEndingsSoFar was at Since. Being ended from outside counts, and so does having started a
	 * run since then, because the run before that one is over, however it ended. Tag is for a questline that has no node, and so has no
	 * record: only being ended from outside is known about one of those.
	 */
	bool EndedSince(int32 Since, const UQuestNodeBase* Node, FGameplayTag QuestlineTag) const;

	bool DoActivate(const FQuestToDo& Item);
	bool DoOffer(const FQuestToDo& Item);
	bool DoGive(const FQuestToDo& Item);
	bool DoStart(const FQuestToDo& Item);
	bool DoStartQuestline(const FQuestToDo& Item);
	bool DoComplete(const FQuestToDo& Item);
	bool DoCompleteQuestline(const FQuestToDo& Item);
	bool DoCompleteNow(const FQuestToDo& Item);
	bool DoCompleteFromOutside(const FQuestToDo& Item);
	bool DoGrantRewards(const FQuestToDo& Item);
	bool DoTellGranted(const FQuestToDo& Item);
	bool DoDeactivate(const FQuestToDo& Item);
	bool DoUtilityWork(const FQuestToDo& Item);
	bool DoBlock(const FQuestToDo& Item);
	bool DoUnblock(const FQuestToDo& Item);

	/**
	 * Activates what a wire leads to. Everything that follows one goes through here: outcomes, Deactivated outputs, a utility node's
	 * Forward output, and a Quest's or a questline's Start.
	 *
	 * Since is from when whatever the wire comes from began. If the run has ended since, only a node that FinishesAtOnce is activated.
	 */
	void FollowWire(const FQuestToDo& Item);
	FQuestToDo MakeFollowWire(FName DestTagName, const UQuestNodeBase* From, int32 Since, EQuestActivationProvenance Provenance) const;

	/** Deactivates what a wire leads to, unless the run it belongs to has ended, which ended that too. */
	void FollowDeactivation(const FQuestToDo& Item);
	void MakeDeactivations(const TArray<FName>& TagNames, const UQuestNodeBase* From, FGameplayTag FromTag, EDeactivationSource Source, int32 Since, TArray<FQuestToDo>& Out) const;

	/**
	 * Completes every questline and every Quest whose exit one of a node's outputs is wired to, the questlines first. Completing Steps and
	 * Quests use this, and so do utility nodes, so it makes no difference which of them reached the exit. Stops once the run the node is
	 * in has ended, because whatever ended it decided how.
	 */
	void ReachQuestlineExit(const FQuestToDo& Item);
	void ReachQuestExit(const FQuestToDo& Item);
	void MakeExits(const UQuestNodeBase* From, int32 Since, const TArray<FQuestGraphResolution>& Questlines, const TArray<FQuestBoundaryCompletion>& Quests, const FOriginatingEventID& EventID, const FQuestObjectiveActivationParams& Forward, TArray<FQuestToDo>& Out) const;

	/** What a completion, a deactivation, or a Quest's start leads to. */
	TArray<FQuestToDo> MakeCompletionFollowers(const FQuestToDo& Item) const;
	TArray<FQuestToDo> MakeDeactivationFollowers(FGameplayTag QuestTag, EDeactivationSource Source, int32 Since, bool bWasActive, bool bPassesItOn = true) const;
	TArray<FQuestToDo> MakeEntries(const FQuestToDo& Item, bool bAnnounceOnly) const;

	/** What an activation comes to: turned away, offered through a giver, or on to the node. */
	EQuestActivationGuardDecision DecideActivation(const UQuestNodeBase& Node, FGameplayTag NodeTag, FGameplayTag IncomingOutcomeTag, bool bBypassGiverGate) const;
	void ActOnActivation(const FQuestToDo& Item);
	void RefuseActivation(const UQuestNodeBase& Node, FGameplayTag NodeTag, FName NodeTagName, EQuestActivationBlocker Reason);

	/** For a quest with Resettable Replay on that has finished before: clears what its last run left, and everything inside it left. */
	void ResetForReplay(const UQuestNodeBase& Node, FGameplayTag NodeTag, bool bBypassPrerequisites);

	/** Clears what the last run left on everything inside a Quest or a questline that has Resettable Replay on. */
	void ResetInsideForReplay(FGameplayTag QuestTag);

	/** Whether an outcome that Resolve Quest stored completes this quest as soon as it is active. */
	bool CompletesAtOnce(FGameplayTag QuestTag) const;

	/** Publishes ENTRY RECORDED for one activation. */
	void AnnounceArrival(FGameplayTag QuestTag, const FQuestObjectiveRuntimeContext& Arrival, double EntryTime) const;
	void TellEntry(const FQuestToDo& Item);

	/**
	 * Asks a reward what it grants, then publishes REWARD GRANTED for each. The grant runs on a copy of the reward that this game
	 * owns, made for this one grant, so the reward on the questline is never written to.
	 */
	void GrantReward(UQuestRewardBase* Reward, const FQuestRewardActivationContext& Incoming, int32 Since);

	/** An Activation Group Listener heard its Setter: activates what the Listener leads to. */
	void ForwardFromGroup(const FQuestToDo& Item);

	/** Loads a questline and starts it. It is in LoadingQuestlines until then. */
	void LoadAndStartQuestline(const FQuestToDo& Item);

	/**
	 * Starts watching a quest's prerequisites. Publishes nothing itself: the two flags are what subscribers were last told, so
	 * the first ReevaluateEnablementWatch after this reports whatever has changed since.
	 */
	void RegisterEnablementWatch(FGameplayTag QuestTag, FName NodeTagName, const FPrerequisiteExpression& Expr, bool bInitialSatisfied, bool bInitialEnabled);
	void OnEnablementLeafFactAdded(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event);
	void OnEnablementLeafFactRemoved(FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event);
	void OnEnablementLeafResolutionRecorded(FGameplayTag Channel, const FQuestResolutionRecordedEvent& Event);
	void OnEnablementLeafEntryRecorded(FGameplayTag Channel, const FQuestEntryRecordedEvent& Event);
	void ReevaluateEnablementWatch(FGameplayTag QuestTag);
	void ClearEnablementWatch(FGameplayTag QuestTag);

	/**
	 * Shared body for all OnEnablementLeaf*** handlers: re-evaluate every active enablement watch.
	 * Per-channel filtering isn't worth the inverse-lookup cost; expression re-eval is cheap.
	 */
	void ReevaluateAllEnablementWatches();
};

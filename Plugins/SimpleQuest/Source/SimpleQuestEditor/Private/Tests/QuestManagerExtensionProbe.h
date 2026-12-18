// SPDX-License-Identifier: MIT

#pragma once

#include "Subsystems/QuestManagerSubsystem.h"
#include "Quests/QuestNodeBase.h"
#include "QuestManagerExtensionProbe.generated.h"

// No knowledge of the built-in passive node classes is required for this hook.
UCLASS(NotBlueprintable)
class UQuestReplacementProbe : public UQuestNodeBase
{
	GENERATED_BODY()
public:
	void Init() { QuestContentGuid = AuthoredNodeGuid = FGuid::NewGuid(); }
	static inline TFunction<void(bool)> OnRegistration;
	void OnRegisteredWithManager() override { if (OnRegistration) OnRegistration(bPassive); }
	static inline int32 Refreshes = 0;
	static inline TWeakObjectPtr<UQuestReplacementProbe> Current;
	// An active graph and a passive extension observe the same replacement independently.
	UPROPERTY()
	bool bPassive = false;
	static inline TFunction<int32()> ReadPeer;
	static inline int32 ValueOnReplacement = -1;
	void OnQuestStateReplaced() override
	{
		if (bPassive)
		{
			ValueOnReplacement = ReadPeer ? ReadPeer() : -1;
			return;
		}
		++Refreshes;
		Current = this;
	}
	void ActivateInternal(FGameplayTag) override {} // Wait for an asynchronous response.
	void Begin(FName Next) { NextNodesOnForward.Add(Next); Activate({}); }
	void Resume() { ForwardActivation(); }
	using UQuestNodeBase::BindForwardActivation;
};

// Consumer of the upstream manager API. Keep the override signatures independent
// of the implementation. A same-named nonvirtual method must fail this build.
UCLASS(NotBlueprintable, Transient)
class UQuestManagerExtensionProbe : public UQuestManagerSubsystem
{
	GENERATED_BODY()
public:
	using UQuestManagerSubsystem::GetNodeSaveKey;
	mutable TArray<FName> Calls;
	bool bAdjustPolicy = false;
	TOptional<EQuestActivationProvenance> OverrideProvenance;
	FName RedirectReceiver, RedirectFrom, RedirectTo;
	mutable TSet<FSoftObjectPath> Filtered;
	FSoftObjectPath Extra, Exclude;
	const TSet<FSoftObjectPath>& GetKnownLoadedGraphPaths() const override
	{
		Calls.Add(TEXT("GetKnownLoadedGraphPaths"));
		Filtered = Super::GetKnownLoadedGraphPaths();
		if (!Extra.IsNull()) Filtered.Add(Extra);
		Filtered.Remove(Exclude);
		return Filtered;
	}
	TFunction<void()> BeforeActivate;
	TFunction<void()> BeforeStash;
	TFunction<void()> AfterStash;
	mutable TFunction<void()> AfterDeferred;
	TFunction<TMap<FGuid, FQuestObjectiveRuntimeContext>()> DeferredOverride;
	TFunction<TMap<FGuid, FSimpleQuestObjectiveSaveState>()> ProgressOverride;
protected:
	void Initialize(FSubsystemCollectionBase& Collection) override { Super::Initialize(Collection); }
	void Deinitialize() override { Super::Deinitialize(); }
	bool ShouldCreateSubsystem(UObject* Outer) const override { return Super::ShouldCreateSubsystem(Outer); }
	void RegisterQuestlineGraph(UQuestlineGraph* Graph) override
	{
		Calls.Add(TEXT("RegisterQuestlineGraph"));
		Super::RegisterQuestlineGraph(Graph);
	}
	void ActivateQuestlineGraph(UQuestlineGraph* Graph, const FQuestObjectiveActivationParams& Params) override
	{
		Calls.Add(TEXT("ActivateQuestlineGraph"));
		Super::ActivateQuestlineGraph(Graph, Params);
	}
	void RestoreQuestlineGraph(UQuestlineGraph* Graph) override
	{
		Calls.Add(TEXT("RestoreQuestlineGraph"));
		Super::RestoreQuestlineGraph(Graph);
	}
	void RestorePendingGraphs() override
	{
		Calls.Add(TEXT("RestorePendingGraphs"));
		Super::RestorePendingGraphs();
	}
	void ArmRestoreOnNextLevelLoad() override
	{
		Calls.Add(TEXT("ArmRestoreOnNextLevelLoad"));
		Super::ArmRestoreOnNextLevelLoad();
	}
	void ActivateNodeByTag(
		FName NodeTagName,
		EQuestActivationProvenance Provenance,
		FGameplayTag IncomingOutcomeTag,
		FName IncomingSourceTag,
		bool bBypassGiverGate,
		bool bBypassPrerequisites) override
	{
		Calls.Add(TEXT("ActivateNodeByTag"));
		if (BeforeActivate) { auto Callback = MoveTemp(BeforeActivate); Callback(); }
		if (!RedirectFrom.IsNone() && (RedirectReceiver.IsNone() || NodeTagName == RedirectReceiver) &&
		    IncomingSourceTag == RedirectFrom)
		{
			IncomingSourceTag = RedirectTo;
			RedirectFrom = NAME_None; // Only the first hop is overridden. Forward must carry the result itself.
		}
		Super::ActivateNodeByTag(NodeTagName, OverrideProvenance.Get(Provenance), IncomingOutcomeTag, IncomingSourceTag, bBypassGiverGate, bAdjustPolicy ? !bBypassPrerequisites : bBypassPrerequisites);
	}
	FQuestAdvancementHold HoldQuestAdvancement(FGameplayTag QuestTag, FName Reason, bool bHoldDeactivation) override
	{
		Calls.Add(TEXT("HoldQuestAdvancement"));
		return Super::HoldQuestAdvancement(QuestTag, Reason, bHoldDeactivation);
	}
	void ReleaseQuestAdvancement(const FQuestAdvancementHold& Hold) override
	{
		Calls.Add(TEXT("ReleaseQuestAdvancement"));
		Super::ReleaseQuestAdvancement(Hold);
	}
	int32 ReleaseAllQuestAdvancementHolds() override
	{
		Calls.Add(TEXT("ReleaseAllQuestAdvancementHolds"));
		return Super::ReleaseAllQuestAdvancementHolds();
	}
	void ChainToNextNodes(
		UQuestNodeBase* CompletedNode,
		FGameplayTag OutcomeTag,
		FName PathIdentity,
		const FOriginatingEventID& OriginatingEventID,
		const FQuestObjectiveActivationParams& InheritedForward) override
	{
		Calls.Add(TEXT("ChainToNextNodes"));
		Super::ChainToNextNodes(CompletedNode, OutcomeTag, PathIdentity, OriginatingEventID, InheritedForward);
	}
	void StashPendingRestore(const TArray<FSoftObjectPath>& Graphs, const TMap<FGuid, FQuestObjectiveRuntimeContext>& Deferred,
		const TMap<FGuid, FSimpleQuestObjectiveSaveState>& ObjectiveStates) override
	{
		Calls.Add(TEXT("StashPendingRestore"));
		if (BeforeStash) { auto Callback = MoveTemp(BeforeStash); Callback(); }
		Super::StashPendingRestore(Graphs, Deferred, ObjectiveStates);
		if (AfterStash) { auto Callback = MoveTemp(AfterStash); Callback(); }
	}
public:
	// Custom adapters may inspect these two views independently of a full save.
	TMap<FGuid, FQuestObjectiveRuntimeContext> CaptureDeferredActivations() const override
	{
		Calls.Add(TEXT("CaptureDeferredActivations"));
		auto Pending = DeferredOverride ? DeferredOverride() : Super::CaptureDeferredActivations();
		if (AfterDeferred) { auto Callback = MoveTemp(AfterDeferred); Callback(); }
		return Pending;
	}
	TMap<FGuid, FSimpleQuestObjectiveSaveState> CaptureObjectiveStates() const override
	{
		Calls.Add(TEXT("CaptureObjectiveStates"));
		return ProgressOverride ? ProgressOverride() : Super::CaptureObjectiveStates();
	}
protected:
	void ResetQuestRunState(FGameplayTag QuestTag) override
	{
		Calls.Add(TEXT("ResetQuestRunState"));
		Super::ResetQuestRunState(QuestTag);
	}
	void EndQuestlineRun(UQuestlineGraph* Graph) override
	{
		Calls.Add(TEXT("EndQuestlineRun"));
		Super::EndQuestlineRun(Graph);
	}
	void EndAllQuestlineRuns() override
	{
		Calls.Add(TEXT("EndAllQuestlineRuns"));
		Super::EndAllQuestlineRuns();
	}
	void ResetQuestState() override
	{
		Calls.Add(TEXT("ResetQuestState"));
		Super::ResetQuestState();
	}
};

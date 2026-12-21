// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "Containers/Ticker.h"
#include "CoreMinimal.h"
#include "ISimpleQuestEditorModule.h"
#include "Utilities/QuestlineGraphTraversalPolicy.h"
#include "Modules/ModuleInterface.h"
#include "NativeGameplayTags.h"

struct FGraphPanelPinFactory;
struct FGraphPanelPinConnectionFactory;

class FQuestlineGraphAssetTypeActions;
class FQuestlineGraphNodeFactory;
class FQuestPIEDebugChannel;
class FSlateStyleSet;
class FSpawnTabArgs;
class SDockTab;

class FSimpleQuestEditor : public ISimpleQuestEditorModule
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

	virtual void RegisterCompilerFactory(FQuestlineCompilerFactoryDelegate InFactory) override;
	virtual void UnregisterCompilerFactory() override;
	virtual TUniquePtr<FQuestlineGraphCompiler> CreateCompiler() const override;
	virtual void RegisterCompiledTags(const FString& GraphPath, const TArray<FName>& TagNames) override;
	/** Makes compiled names available to native transaction records before post-undo graph reconciliation. */
	void RegisterTagsForUndoRedo(const TSet<FName>& TagNames);
	virtual void RecordCompiledTagRenames(UQuestlineGraph& Graph, const TMap<FName, FName>& Renames) override;
	virtual bool HasPendingTagRenameSource(FName Tag) const override;
	virtual bool IsTagRenameAwaitingPublication(const UQuestlineGraph& Graph, FName CurrentName) const override;
	virtual void BeginCompileBatch() override;
	virtual bool BeginStandaloneCompileBatch() override;
	virtual void BeginSaveCompileBatch() override;
	virtual void EndCompileBatch() override;
	TMap<FString, TArray<FName>> CompiledTagRegistry; // keyed by graph package path
	
	virtual void CompileAllQuestlineGraphs() override;
	virtual void CollectLinkedNeighborhood(UQuestlineGraph* Primary, TArray<UQuestlineGraph*>& OutNeighborhood) const override;
	virtual bool CompileQuestlineAndNeighborhood(UQuestlineGraph* Primary, int32& OutCompiledCount) override;
	
	FOnQuestlineCompiled QuestlineCompiledDelegate;
	virtual FOnQuestlineCompiled& OnQuestlineCompiled() override { return QuestlineCompiledDelegate; }
	
	virtual bool ExportQuestline(UQuestlineGraph* Graph,
		const FString& FormatName,
		const UQuestImportMapping* Mapping,
		TMap<FString, FString>& OutFiles,
		TArray<FString>& OutWarnings,
		FString& OutError) override;
	
	virtual bool ImportQuestline(const TMap<FString, FString>& Files,
		const FString& FormatName,
		const FString& DestPackagePath,
		const UQuestImportMapping* Mapping,
		FString& OutAssetPath,
		TArray<FString>& OutWarnings,
		FString& OutError) override;
	
	virtual bool PlanInPlaceImport(const TMap<FString, FString>& Files,
		const FString& FormatName,
		UQuestlineGraph* Target,
		const UQuestImportMapping* Mapping,
		bool bResetAbsent,
		FQuestInPlacePlan& OutPlan,
		FString& OutError) override;

	virtual bool ApplyInPlaceImport(const TMap<FString, FString>& Files,
		const FString& FormatName,
		UQuestlineGraph* Target,
		const UQuestImportMapping* Mapping,
		bool bResetAbsent,
		bool bDeleteOrphans,
		const FQuestInPlacePlan& ReviewedPlan,
		FQuestInPlacePlan& OutAppliedPlan,
		FString& OutError) override;
	
	/** Editor-side PIE debug channel. Lifetime managed by this module. Access via GetPIEDebugChannel(). */
	static FQuestPIEDebugChannel* GetPIEDebugChannel();

	/**
	 * True once RegisterTagsFromAssetRegistry has put every compiled questline tag in the tag tree. Until then, asking
	 * whether a questline tag is registered gets "no" for tags that are fine: registration waits for the asset registry's
	 * startup scan, which finishes seconds after the editor's windows, and any tabs restored with them, are built.
	 */
	bool AreCompiledTagsRegistered() const { return bCompiledTagsRegistered; }

	/** Fires once, when AreCompiledTagsRegistered turns true. Anything that reads tag registration at startup waits on it. */
	FSimpleMulticastDelegate& OnCompiledTagsRegistered() { return CompiledTagsRegisteredDelegate; }

private:
#if WITH_DEV_AUTOMATION_TESTS
	void BeginPublicationTest(class FAutomationTestBase* Test);
	void EndPublicationTest(class FAutomationTestBase* Test);
	TUniqueFunction<void()> RestorePublication;
#endif
	TSharedPtr<FQuestlineGraphAssetTypeActions> QuestlineGraphAssetTypeActions;

	/** Renames from an in-memory compile whose package has yet to save successfully. */
	TMap<TWeakObjectPtr<UQuestlineGraph>, TMap<FName, FName>> UnsavedTagRenames;
	struct FSavedQuestCompilation
	{
		TArray<FName> Tags;
		FString DisplayID;
		TArray<FString> DisplayRecords;
	};
	TMap<FString, FSavedQuestCompilation> SavedQuestCompilations;

	/** Candidate tags needed by the working editor graph, excluded from the generated INI until save success. */
	TMap<FString, TArray<FName>> UnpublishedTagsByPackage;
	struct FPendingTagRename
	{
		TWeakObjectPtr<UQuestlineGraph> Graph;
		FGuid PlacementGuid;
		FName Destination;
		TSharedPtr<struct FQuestTagRedirectTransaction> Transaction;
		bool IsCurrent(FName Source) const;
	};
	TMap<FName, FPendingTagRename> PendingRedirectWrites;
	TSet<FName> BatchTagRenameSources;
	TSet<FName> AttemptedTagRenameRetries;
	TSharedPtr<struct FQuestTagRedirectTransaction> BatchRenameTransaction;
	void QueueTagRenames(UQuestlineGraph& Graph, const TMap<FName, FName>& Renames, bool bPartOfCompile);
	void PublishTagRenames(const TMap<FName, FName>& Renames, const TSharedPtr<FQuestTagRedirectTransaction>& Transaction, bool bLate);
	void FlushTagRenames();
	void OnQuestUndoRedo();
	FTSTicker::FDelegateHandle SavedCompilationTicker;
	FTSTicker::FDelegateHandle RenameRecoveryTicker;
	void BeforeAssetSave(UObject* Asset, class FObjectPreSaveContext Context);
	bool RecoverSavedRenames(float);
	FDelegateHandle TagReferencePreSaveHandle;
	FDelegateHandle TagReferenceAssetLoadedHandle;
	TArray<FName> UndoRedoTagNames;
	void OnQuestPackageSaved(const FString& Filename, UPackage* Package, class FObjectPostSaveContext Context);
	bool FlushSavedCompilations(float DeltaTime);
	void ApplySavedCompilations();

	/**
	 * Every other SimpleQuest asset's browser identity, registered together and unregistered together so the two
	 * lists cannot fall out of step.
	 */
	TArray<TSharedRef<class IAssetTypeActions>> QuestAssetTypeActions;
	TSharedPtr<FQuestlineGraphNodeFactory> QuestlineGraphNodeFactory;
	TSharedPtr<FGraphPanelPinConnectionFactory> QuestlineConnectionFactory;
	
	TSharedPtr<FSlateStyleSet> StyleSet;
	
	FQuestlineCompilerFactoryDelegate CompilerFactory;

	
	TArray<TUniquePtr<FNativeGameplayTag>> CompiledNativeTags;

	TUniquePtr<FQuestPIEDebugChannel> PIEDebugChannel;
	
	void MigrateLegacyTagsIni();
	static FString GetCompiledTagsIniPath();
	
	void RegisterTagsFromAssetRegistry();
	void OnAssetRemoved(const FAssetData& AssetData);
	void WriteCompiledTagsIni() const;
	static FString GetCompiledDisplayIniPath();
	virtual void AccumulateCompiledDisplay(const UQuestlineGraph* Graph) override;   // per-graph, in-memory
	void FlushCompiledDisplayIni();                                                  // one read-modify-write per batch
	void RemoveCompiledDisplaySection(const FString& EffectiveID) const;             // immediate (asset removal)
	void RebuildNativeTags(bool bRefreshTree = false);

	/**
	 * Drops generated data for questlines that no longer exist. Deletion outside the editor - a git checkout, a file
	 * removed by hand, a harness cleaning up - never fires OnAssetRemoved, so display sections and tag registry
	 * entries accumulate with nothing to remove them.
	 *
	 * Keyed on the ASSET REGISTRY, never on what compiled: a questline that failed to compile still exists, and
	 * pruning by "did I see it this batch" would delete the display data of everything that errored.
	 */
	void ReconcileGeneratedDataAgainstAssets();
	
	/**
	 * Bound to USimpleQuestSettings::OnPickerCategoriesChanged in StartupModule. Walks every open Blueprint
	 * editor and calls ReconstructNode on K2 nodes whose pickers consult the changed settings, so existing
	 * picker widgets re-query GetPinMetaData and reflect the new categories without designers having to
	 * close + reopen the BP. ReconstructNode preserves pin connections + node placement; only the picker's
	 * Slate widget gets rebuilt, picking up the fresh Categories filter.
	 */
	void HandlePickerCategoriesChanged();
	FDelegateHandle PickerCategoriesChangedHandle;
	
	bool bIsRegisteringTags = false;
	bool bCompiledTagsRegistered = false;
	FSimpleMulticastDelegate CompiledTagsRegisteredDelegate;

	TSharedRef<SDockTab> SpawnStaleQuestTagsTab(const FSpawnTabArgs& Args);

	static const FName StaleQuestTagsTabId;

	/**
	 * Incremental: registers FNativeGameplayTags for any names in TagNames not already in the
	 * current native-tag set. Each FNativeGameplayTag ctor calls AddNativeGameplayTag → the tag
	 * becomes findable via RequestGameplayTag immediately, without needing a tree rebuild.
	 * Tree rebuild is deferred to EndCompileBatch (or RebuildNativeTags's full path).
	 *
	 * Shared between RebuildNativeTags's full rebuild loop and the per-graph batch path so the
	 * state-fact expansion logic stays in one place.
	 */
	void AddNativeTagsForGraph(const TArray<FName>& TagNames);

	/**
	 * Surgically unregister native tags a removed/recompiled graph no longer owns - but ONLY those no OTHER still-registered
	 * graph claims (shared tags like SimpleQuest.Outcome.Reached are registered by many graphs; unregistering one on a single
	 * removal would silently break every other graph resolving against it). Destroys just the orphaned FNativeGameplayTags +
	 * one tree refresh - O(removed) not the full O(all-tags) RebuildNativeTags(true) teardown. CALLER CONTRACT: CompiledTag-
	 * Registry must ALREADY reflect the post-change state (removed graph gone / recompiled graph's new tags in), so the
	 * "still claimed by another" check sees the correct remaining set.
	 */
	void RemoveNativeTagsForGraph(const TArray<FName>& RemovedTagNames);

	/** Stale tag names accumulated across a compile batch; consumed surgically in EndCompileBatch */
	TSet<FName> BatchStaleNames;   
	
	/**
	 * Parallel index for AddNativeTagsForGraph's O(1) "already registered?" check. Stays in sync
	 * with CompiledNativeTags. Reset() in lockstep with the array.
	 */
	TSet<FName> CompiledNativeTagNames;

	/**
	 * Display records accumulated during a compile (keyed by EffectiveID), coalesced to one ini write in
	 * EndCompileBatch - mirrors how CompiledTagRegistry defers WriteCompiledTagsIni.
	 */
	TMap<FString, TArray<FString>> PendingDisplaySections;

	bool bBatchActive = false;
	bool bWaitForPackageSave = false;
	bool bBatchHasStaleTags = false;
	bool bBatchAddedNewTag = false;
};

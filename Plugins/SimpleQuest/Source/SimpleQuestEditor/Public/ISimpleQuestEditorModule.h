// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "Utilities/QuestlineGraphTraversalPolicy.h"

#include "CoreMinimal.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Resolver/QuestInPlacePlan.h"

class UQuestImportMapping;
class UQuestlineGraph;
class FQuestlineGraphCompiler;
class FQuestlineGraphTraversalPolicy;
DECLARE_DELEGATE_RetVal(TUniquePtr<FQuestlineGraphTraversalPolicy>, FQuestTraversalFactory);

// Factory delegate type. Must return a valid non-null compiler instance.
DECLARE_DELEGATE_RetVal(TUniquePtr<FQuestlineGraphCompiler>, FQuestlineCompilerFactoryDelegate);

DECLARE_MULTICAST_DELEGATE_TwoParams(FOnQuestlineCompiled, const FString& /*PackagePath*/, bool /*bSuccess*/);

/**
 * Public interface for the SimpleQuestEditor module.
 *
 * External modules should access this interface via ISimpleQuestEditorModule::Get() rather than depending on the concrete
 * FSimpleQuestEditor class.
 *
 * To provide a custom questline graph compiler, register a factory delegate during your module's StartupModule and unregister
 * it in ShutdownModule:
 *
 *   ISimpleQuestEditorModule::Get().RegisterCompilerFactory(
 *       FQuestlineCompilerFactoryDelegate::CreateLambda([]()
 *       {
 *           return MakeUnique<FMyCustomCompiler>();
 *       }));
 */
class SIMPLEQUESTEDITOR_API ISimpleQuestEditorModule : public IModuleInterface
{
public:
    static ISimpleQuestEditorModule& Get()
    {
        return FModuleManager::GetModuleChecked<ISimpleQuestEditorModule>("SimpleQuestEditor");
    }

    static bool IsAvailable()
    {
        return FModuleManager::Get().IsModuleLoaded("SimpleQuestEditor");
    }

    /**
     * Register a factory that produces custom FQuestlineGraphCompiler instances. Only one factory may be registered at
     * a time. Registering a second factory will replace the first. Unregister in your module's ShutdownModule.
     */
    virtual void RegisterCompilerFactory(FQuestlineCompilerFactoryDelegate InFactory) = 0;

    /** Remove the currently registered compiler factory, restoring the default compiler. */
    virtual void UnregisterCompilerFactory() = 0;

    /** Creates a compiler instance using the registered factory if one exists, otherwise returns the default FQuestlineGraphCompiler. */
    virtual TUniquePtr<FQuestlineGraphCompiler> CreateCompiler() const = 0;

    // Module-owned. Do not retain a reference beyond the current operation.
    virtual void RegisterTraversalPolicyFactory(FQuestTraversalFactory Factory);
    virtual void UnregisterTraversalPolicyFactory();
    virtual const FQuestlineGraphTraversalPolicy& GetTraversalPolicy() const;

    
    /**
     * Begin / End a compile batch. Inside a batch, RegisterCompiledTags defers WriteCompiledTagsIni and the native-tag tree
     * rebuild to EndCompileBatch - incremental AddNativeTagsForGraph calls keep mid-batch RequestGameplayTag lookups working,
     * then one coalesced rebuild and redirect update occur when the batch closes.
     *
     * BeginCompileBatch must be paired with EndCompileBatch. Use ON_SCOPE_EXIT for cancel safety.
     */
    virtual void BeginCompileBatch() = 0;

    /** The public single-graph compiler uses the same publication boundary as a multi-graph operation. */
    virtual bool BeginStandaloneCompileBatch() { return false; }

    /** Compile native preview tags now and persist them only after Unreal confirms a package save. */
    virtual void BeginSaveCompileBatch() { BeginCompileBatch(); }
    virtual void EndCompileBatch() = 0;

    /**
     * Register native Gameplay Tags produced at graph compilation time. For each quest tag registered, the corresponding WorldState
     * fact tags (Active, Succeeded, Failed, PendingGiver) are automatically registered in the same pass. Any caller - compiler,
     * importer, or procedural generator - receives this guarantee by calling through this interface.
     */
    virtual void RegisterCompiledTags(const FString& GraphPath, const TArray<FName>& TagNames) = 0;

    /** Collect compiled renames for this batch. Save batches hold them until the asset saves. */
    virtual void RecordCompiledTagRenames(UQuestlineGraph& Graph, const TMap<FName, FName>& Renames) {}

    /** Whether a preview, save, or retry still needs this canonical tag as a redirect source. */
    virtual bool HasPendingTagRenameSource(FName Tag) const { return false; }

    /** A previous publication still needs this node at its current name before another rename can publish. */
    virtual bool IsTagRenameAwaitingPublication(const UQuestlineGraph& Graph, FName CurrentName) const { return false; }

    /**
     * Collects every UQuestlineGraph asset connected to Primary via LinkedQuestline references - both forward
     * (assets Primary references) and backward (assets that reference Primary), transitively closed with a
     * visited set to handle cycles. Walks the Asset Registry's package dependency graph (EDependencyCategory::Package,
     * covers hard + soft refs; LinkedGraph is TSoftObjectPtr). Sync-loads each neighbor on first discovery.
     * Output excludes Primary itself - caller compiles Primary separately.
     *
     * Used by single-asset Compile to auto-compile the linked neighborhood so contextual tags across assets
     * stay in sync without requiring Compile All.
     */
    virtual void CollectLinkedNeighborhood(UQuestlineGraph* Primary, TArray<UQuestlineGraph*>& OutNeighborhood) const = 0;

    /**
     * Compile Primary and its linked neighborhood as one batch, coalescing the tag-tree rebuild and the redirect write
     * the way the editor's Compile action does. Returns whether every graph compiled; OutCompiledCount reports how many
     * were touched, Primary included.
     *
     * Exists so a caller that MUTATES a questline can leave it consistent without owning the compiler's sequencing. A
     * questline that LINKS this one embeds its compiled data (node aliases, entry-step tags), so compiling the target
     * alone would fix the asset and leave every linked parent describing a graph that no longer exists.
     *
     * The caller reports compile errors and the result. Redirect publication is reported by the containing batch.
     */
    virtual bool CompileQuestlineAndNeighborhood(UQuestlineGraph* Primary, int32& OutCompiledCount) = 0;
    
    virtual void CompileAllQuestlineGraphs() = 0;

    // ---------------------------------------------------------------------------------------------
    // Resolver operations
    //
    // Data in, structured result out. These exist because the resolver previously had no entry point that was not a
    // console command: an external module could DESERIALIZE a plan but never PRODUCE one, so driving import or export
    // meant typing a command and parsing the log for whether it worked. Everything below returns what happened
    // instead of narrating it.
    //
    // FILES ARE FILE NAME -> FILE CONTENT, the same shape ISimpleQuestDataFormat speaks. Nothing here touches disk; a
    // caller that wants folders uses Resolver/QuestDataFormatIO.h on either side.
    // ---------------------------------------------------------------------------------------------

    /**
     * Serializes a questline through the named format. Returns false and fills OutError on an unknown format or a
     * provider that could not serialize.
     */
    virtual bool ExportQuestline(UQuestlineGraph* Graph, const FString& FormatName, const UQuestImportMapping* Mapping, TMap<FString, FString>& OutFiles, TArray<FString>& OutWarnings, FString& OutError) = 0;

    /**
     * Creates a NEW questline asset at DestPackagePath from Files. Returns the created asset's path in OutAssetPath.
     * For updating an existing questline, plan and apply instead - this path deliberately cannot overwrite.
     */
    virtual bool ImportQuestline(const TMap<FString, FString>& Files,
        const FString& FormatName,
        const FString& DestPackagePath,
        const UQuestImportMapping* Mapping,
        FString& OutAssetPath,
        TArray<FString>& OutWarnings,
        FString& OutError) = 0;

    /**
     * Plans what importing Files into Target WOULD change, without changing anything. The returned plan carries its
     * entries, warnings and fingerprints of the files and target it was built from.
     */
    virtual bool PlanInPlaceImport(const TMap<FString, FString>& Files,
        const FString& FormatName,
        UQuestlineGraph* Target,
        const UQuestImportMapping* Mapping,
        bool bResetAbsent,
        FQuestInPlacePlan& OutPlan,
        FString& OutError) = 0;

    /**
     * Applies a previously planned import. PASS THE SAME FILES that produced the plan: they are re-read and
     * re-planned, because a plan is only honest about what will run if what runs is planned from the same data.
     *
     * A reviewed plan is refused if the files, target or resulting changes have since changed. The caller may
     * deliberately apply without a review by passing a default-constructed plan. bDeleteOrphans permits deletion
     * of the orphaned nodes listed by planning.
     *
     * A true return means the request was processed. Inspect OutAppliedPlan.Execution for refused, skipped or
     * deferred work, writes and compilation status. A failed recompile leaves the edits available for correction.
     *
     * The caller owns the transaction. This deliberately does not open one, so an apply can join a larger undo step.
     */
    virtual bool ApplyInPlaceImport(const TMap<FString, FString>& Files,
        const FString& FormatName,
        UQuestlineGraph* Target,
        const UQuestImportMapping* Mapping,
        bool bResetAbsent,
        bool bDeleteOrphans,
        const FQuestInPlacePlan& ReviewedPlan,
        FQuestInPlacePlan& OutAppliedPlan,
        FString& OutError) = 0;
    
    /**
     * Record this graph's freshly compiled display data for the deferred display-ini write. Cheap + in-memory - the
     * file write is coalesced to once per batch in EndCompileBatch, the same way RegisterCompiledTags defers WriteCompiledTagsIni.
     */
    virtual void AccumulateCompiledDisplay(const UQuestlineGraph* Graph) = 0;

    virtual FOnQuestlineCompiled& OnQuestlineCompiled() = 0;

private:
	FQuestTraversalFactory TraversalFactory;
	mutable TUniquePtr<FQuestlineGraphTraversalPolicy> Traversal;
};

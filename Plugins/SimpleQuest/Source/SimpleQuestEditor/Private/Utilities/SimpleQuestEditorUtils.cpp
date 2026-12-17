// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Utilities/SimpleQuestEditorUtils.h"
#include "EdGraph/EdGraph.h"
#include "UObject/UObjectIterator.h"
#include "Utilities/QuestPublicationFiles.h"
#include "DataTableEditorUtils.h"
#include "DiffUtils.h"
#include "SimpleQuestEditor.h"
#include "SimpleQuestLog.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "EditorWorldUtils.h"
#include "EngineUtils.h"
#include "GameplayTagsManager.h"
#include "GameplayTagsSettings.h"
#include "HAL/FileManager.h"
#include "ISimpleQuestEditorModule.h"
#include "ToolMenu.h"
#include "ToolMenus.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Components/SimpleCoreObserverComponent.h"
#include "Components/QuestGiverComponent.h"
#include "Components/QuestObserverComponent.h"
#include "Components/QuestTriggerComponent.h"
#include "Engine/InheritableComponentHandler.h"
#include "Engine/SCS_Node.h"
#include "K2Nodes/K2Node_CompleteObjectiveWithOutcome.h"
#include "Misc/FileHelper.h"
#include "Misc/ITransaction.h"
#include "Misc/OutputDeviceNull.h"
#include "Misc/PackagePath.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopedSlowTask.h"
#include "Nodes/QuestlineNode_Knot.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupExit.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupEntry.h"
#include "Nodes/Groups/QuestlineNode_PrerequisiteRuleEntry.h"
#include "Nodes/Groups/QuestlineNode_PrerequisiteRuleExit.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteAnd.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteNot.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteOr.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteBase.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteFactTag.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteOutcome.h"
#include "Nodes/QuestlineNode_Step.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/Utility/QuestlineNode_PrereqGate.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/SavePackage.h"
#include "UObject/UnrealType.h"
#include "Objectives/QuestObjective.h"
#include "Quests/QuestlineGraph.h"
#include "Quests/QuestNodeBase.h"
#include "Resolver/QuestEdgeVerbs.h"
#include "Toolkit/QuestlineGraphEditor.h"
#include "Types/PrereqExaminerTypes.h"
#include "Types/QuestPinRole.h"
#include "Utilities/GroupExaminerTypes.h"
#include "Utilities/QuestlineGraphTraversalPolicy.h"
#include "Utilities/QuestTagComposer.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionActorDescInstance.h"
#include "WorldPartition/WorldPartitionHelpers.h"


namespace
{
    /** (ContextualTag, ParentAssetDisplayName) pairs - shared output of the AR walk for a single editor node. */
    struct FQuestContextualTagMatch
    {
        FGameplayTag Tag;
        FText ParentAssetDisplayName;
    };

	/**
	 * Scans the Asset Registry for questline assets (other than this node's home) whose CompiledQuestTags contain an
	 * entry ending with this node's relative path. Returns one match per compiled-tag hit, with the parent asset's
	 * display name (DisplayName override if present, otherwise asset name). Used by both the tag-only and
	 * actor-entry public accessors below.
	 *
	 * Reaches assets that link the home INDIRECTLY, not just its immediate parents - a chapter that links a routine
	 * which in turn links a shared sub-questline still contributes its perspective on that sub-questline's nodes.
	 */
    TArray<FQuestContextualTagMatch> CollectContextualTagMatchesForEditorNode(const UQuestlineNode_ContentBase* ContentNode)
    {
        TArray<FQuestContextualTagMatch> Result;
        if (!ContentNode) return Result;

        const FGameplayTag CompiledTag = FSimpleQuestEditorUtilities::FindCompiledTagForNode(ContentNode);
        if (!CompiledTag.IsValid()) return Result;

        UEdGraph* Graph = ContentNode->GetGraph();
        if (!Graph) return Result;

        UObject* Outer = Graph->GetOuter();
        while (UQuestlineNode_Quest* QuestNode = Cast<UQuestlineNode_Quest>(Outer))
        {
            UEdGraph* QuestGraph = QuestNode->GetGraph();
            if (!QuestGraph) return Result;
            Outer = QuestGraph->GetOuter();
        }
        const UQuestlineGraph* HomeAsset = Cast<UQuestlineGraph>(Outer);
        if (!HomeAsset) return Result;

        const FName HomePackageName = HomeAsset->GetOutermost()->GetFName();
        const FString HomeID = HomeAsset->GetQuestlineID().IsEmpty() ? HomeAsset->GetName() : HomeAsset->GetQuestlineID();
    	const FString ExpectedPrefix = FQuestTagComposer::IdentityNamespace + FSimpleQuestEditorUtilities::SanitizeQuestlineTagSegment(HomeID) + TEXT(".");
    	const FString CompiledTagStr = CompiledTag.GetTagName().ToString();
        if (!CompiledTagStr.StartsWith(ExpectedPrefix)) return Result;
        const FString RelativePath = CompiledTagStr.RightChop(ExpectedPrefix.Len());
        const FString SuffixToMatch = FString::Printf(TEXT(".%s"), *RelativePath);

    	IAssetRegistry& AR = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
    	TArray<FAssetData> QuestlineAssets;
    	AR.GetAssetsByClass(UQuestlineGraph::StaticClass()->GetClassPathName(), QuestlineAssets);

    	// Filter to assets that reach the home asset's package through a chain of questline references. An asset with no
    	// such chain can't have a LinkedQuestline node reaching this node, so its tags can't legitimately be contextualized
    	// inlinings of it. They're at most coincidental leaf-name collisions. Without this filter, two unrelated graphs
    	// with same-named leaf nodes (e.g. both have a "Step") cross-attribute each other's actor observers via the
    	// suffix-match logic below, producing false "(via OtherAsset)" entries on the expanded node panel.
    	//
    	// The walk is TRANSITIVE because LinkedQuestline placements nest. A Step inside an asset that is linked by an asset
    	// that is itself linked by a third asset carries a contextual tag rooted at that third asset, and only that asset's
    	// compile emits it. Asking for direct referencers alone finds the immediate parent and stops, hiding every
    	// perspective above it - and with it every actor subscribed through one. Expansion continues only through packages
    	// that are themselves questline assets, so the frontier stays bounded by the questline count, not the project's.
    	TSet<FName> QuestlinePackageNames;
    	QuestlinePackageNames.Reserve(QuestlineAssets.Num());
    	for (const FAssetData& AssetData : QuestlineAssets) QuestlinePackageNames.Add(AssetData.PackageName);

    	TSet<FName> ReferencerSet;
    	TArray<FName> PackagesToExpand;
    	PackagesToExpand.Add(HomePackageName);
    	while (!PackagesToExpand.IsEmpty())
    	{
    		const FName PackageToExpand = PackagesToExpand.Pop(EAllowShrinking::No);
    		TArray<FName> DirectReferencers;
    		AR.GetReferencers(PackageToExpand, DirectReferencers);

    		for (const FName& ReferencerPackage : DirectReferencers)
    		{
    			if (ReferencerPackage == HomePackageName || !QuestlinePackageNames.Contains(ReferencerPackage)) continue;

    			bool bAlreadySeen = false;
    			ReferencerSet.Add(ReferencerPackage, &bAlreadySeen);
    			if (!bAlreadySeen) PackagesToExpand.Add(ReferencerPackage);
    		}
    	}

    	UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("CollectContextualTagMatches: home package '%s' - %d questline asset(s) "
    		"reference it directly or transitively"), *HomePackageName.ToString(), ReferencerSet.Num());

    	for (const FAssetData& AssetData : QuestlineAssets)
    	{
    		if (AssetData.PackageName == HomePackageName) continue;
    		if (!ReferencerSet.Contains(AssetData.PackageName)) continue;

            const FString CompiledTagsJoined = AssetData.GetTagValueRef<FString>(TEXT("CompiledQuestTags"));
            if (CompiledTagsJoined.IsEmpty()) continue;

            const FString FriendlyStr = AssetData.GetTagValueRef<FString>(TEXT("DisplayName"));
            const FText OuterDisplay = !FriendlyStr.IsEmpty() ? FText::FromString(FriendlyStr) : FText::FromName(AssetData.AssetName);

            // Compute the outer asset's expected prefix. Each outer asset's CompiledQuestTags carries both
            // ContextualTag-form entries (rooted at the outer's own QuestlineID) AND asset-scoped alias entries
            // that root at descendant home assets. Without the prefix filter below, suffix-matching would catch
            // the aliases too - producing false-positive "(via OuterAsset)" attributions for observers / givers
            // that subscribe through the home asset's own compile only.
            const FString OuterAssetID = AssetData.GetTagValueRef<FString>(TEXT("QuestlineEffectiveID"));
            const FString EffectiveOuterID = OuterAssetID.IsEmpty() ? AssetData.AssetName.ToString() : OuterAssetID;
            const FString OuterExpectedPrefix = FQuestTagComposer::IdentityNamespace + FSimpleQuestEditorUtilities::SanitizeQuestlineTagSegment(EffectiveOuterID) + TEXT(".");

            TArray<FString> CompiledTagStrs;
            CompiledTagsJoined.ParseIntoArray(CompiledTagStrs, TEXT("|"));

            // Build a lookup of outer's compiler-stamped contextual→alias pairs so we can verify each suffix-matched
            // contextual is actually an inlining of THIS home node (carries an alias equal to home's compiled tag),
            // not just a coincidental leaf-name collision in the outer's own top-level structure.
            const FString AliasPairsJoined = AssetData.GetTagValueRef<FString>(TEXT("CompiledNodeAliases"));
            TMap<FString, TArray<FString>> OuterAliasesByContextual;
            if (!AliasPairsJoined.IsEmpty())
            {
                TArray<FString> PairStrs;
                AliasPairsJoined.ParseIntoArray(PairStrs, TEXT("|"));
                for (const FString& PairStr : PairStrs)
                {
                    FString ContextualPart, AliasPart;
                    if (PairStr.Split(TEXT("="), &ContextualPart, &AliasPart))
                    {
                        OuterAliasesByContextual.FindOrAdd(ContextualPart).Add(AliasPart);
                    }
                }
            }

            for (const FString& TagStr : CompiledTagStrs)
            {
                if (TagStr.Len() <= SuffixToMatch.Len()) continue;
                if (!TagStr.EndsWith(SuffixToMatch)) continue;
                // Only consider tags rooted under the outer asset's QuestlineID prefix. Asset-scoped alias entries
                // (compiler-emitted under multi-tag) start with the HOME asset's prefix and don't belong to
                // this outer's "contextual" perspective on the home node.
                if (!TagStr.StartsWith(OuterExpectedPrefix)) continue;

                // Discriminate legitimate inlinings from coincidental leaf-name collisions. A legitimate inlining of
                // this home node carries an alias matching the home's compiled tag (its standalone-perspective form);
                // an unrelated top-level node in the outer that happens to share a leaf name has no such alias.
                const TArray<FString>* AliasList = OuterAliasesByContextual.Find(TagStr);
                if (!AliasList || !AliasList->Contains(CompiledTagStr)) continue;

                const FGameplayTag ContextualTag = FGameplayTag::RequestGameplayTag(FName(*TagStr), false);
                if (!ContextualTag.IsValid()) continue;

                FQuestContextualTagMatch Match;
                Match.Tag = ContextualTag;
                Match.ParentAssetDisplayName = OuterDisplay;
                Result.Add(Match);
            }
        }
        return Result;
    }
}

FString FSimpleQuestEditorUtilities::SanitizeQuestlineTagSegment(const FString& InLabel)
{
	FString Result = InLabel.TrimStartAndEnd();
	for (TCHAR& Ch : Result)
	{
		if (!FChar::IsAlnum(Ch) && Ch != TEXT('_'))
		{
			Ch = TEXT('_');
		}
	}
	return Result;
}

FText FSimpleQuestEditorUtilities::GetTagLeafLabel(FName TagName)
{
	return FText::FromString(FName::NameToDisplayString(FQuestTagComposer::GetLeafSegment(TagName), false));
}

FText FSimpleQuestEditorUtilities::GetOutcomeLabel(FName TagName)
{
	return FQuestTagComposer::IsOutcomeTag(TagName)
		? FQuestTagComposer::FormatOutcomeForDisplay(TagName)
		: GetTagLeafLabel(TagName);
}

FName FSimpleQuestEditorUtilities::PinCategoryForEdgeVerb(const FString& Verb)
{
	return QuestEdgeVerbs::PinCategoryForVerb(Verb);
}

void FSimpleQuestEditorUtilities::NotifyGraphAndDescendants(UEdGraph* Graph)
{
	if (!Graph) { return; }
	Graph->NotifyGraphChanged();
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (const UQuestlineNode_Quest* QuestNode = Cast<UQuestlineNode_Quest>(Node))
		{
			NotifyGraphAndDescendants(QuestNode->GetInnerGraph());
		}
	}
}

bool FSimpleQuestEditorUtilities::IsGraphReachableFromRoot(const UEdGraph* Graph, const UEdGraph* RootGraph)
{
	// Walk all the way up, not one level: a Quest node still in its parent graph is unreachable all the same when that
	// parent graph belongs to a Quest node that was deleted.
	while (Graph)
	{
		if (Graph == RootGraph) return true;

		UQuestlineNode_Quest* QuestNode = Cast<UQuestlineNode_Quest>(Graph->GetOuter());
		const UEdGraph* ParentGraph = QuestNode ? Cast<UEdGraph>(QuestNode->GetOuter()) : nullptr;
		if (!ParentGraph || !ParentGraph->Nodes.Contains(QuestNode)) return false;

		Graph = ParentGraph;		
	}
	return false;
}

TArray<FName> FSimpleQuestEditorUtilities::CollectExitOutcomeTagNames(const UEdGraph* Graph)
{
	TArray<FName> Result;
	if (!Graph) return Result;
	for (const UEdGraphNode* Node : Graph->Nodes)
	{
		if (const UQuestlineNode_Exit* ExitNode = Cast<UQuestlineNode_Exit>(Node))
		{
			if (ExitNode->OutcomeTag.IsValid())
			{
				Result.AddUnique(ExitNode->OutcomeTag.GetTagName());
			}
		}
	}
	return Result;
}

TArray<FObjectivePathDescriptor> FSimpleQuestEditorUtilities::DiscoverObjectivePaths(TSubclassOf<UQuestObjective> ObjectiveClass)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSimpleQuestEditorUtilities_DiscoverObjectivePaths);
	
	if (!ObjectiveClass) return {};
	
	TArray<FObjectivePathDescriptor> AllPaths;

	// ── Source 1: K2 node scan (Blueprint graphs) ──
	// Each K2 placement resolves via UK2Node_CompleteObjectiveWithOutcome::ResolvePathIdentity (single source
	// of truth across the K2 node, the title-display path, and discovery here):
	//   PathName (dynamic) > "Dynamic N" (dynamic, wired no PathName) > OutcomeTag.GetTagName() (static).
	// The out-param tells us which branch fired so we can stamp bIsRegisteredTag at the source - the
	// compiler then registers only registered-tag identities at the tag manager root, without relying
	// on string-shape heuristics that a designer-authored dotted PathName could defeat.
	if (UBlueprint* Blueprint = Cast<UBlueprint>(ObjectiveClass->ClassGeneratedBy))
	{
		TArray<UEdGraph*> AllGraphs;
		Blueprint->GetAllGraphs(AllGraphs);
		for (UEdGraph* Graph : AllGraphs)
		{
			TArray<UK2Node_CompleteObjectiveWithOutcome*> Nodes;
			Graph->GetNodesOfClass(Nodes);
			for (const UK2Node_CompleteObjectiveWithOutcome* Node : Nodes)
			{
				FGameplayTag Outcome;
				const FName ResolvedPath = Node->ResolvePathIdentity(&Outcome);
				if (!ResolvedPath.IsNone())
				{
					AllPaths.AddUnique({ ResolvedPath, Outcome });
				}
				// Else: misconfigured placement (no PathName, no OutcomeTag default, no wire). Discovery
				// silently skips; ValidateNodeDuringCompilation flags it as a Warning at compile time.
			}
		}
	}

	// ── Source 2: UPROPERTY reflection scan (ObjectiveOutcome meta) ──
	// Always carries a valid Outcome tag
	if (const UQuestObjective* CDO = GetDefault<UQuestObjective>(ObjectiveClass))
	{
		for (TFieldIterator<FStructProperty> PropIt(ObjectiveClass); PropIt; ++PropIt)
		{
			if (PropIt->Struct == FGameplayTag::StaticStruct()
				&& PropIt->HasMetaData(TEXT("ObjectiveOutcome")))
			{
				const FGameplayTag* Tag = PropIt->ContainerPtrToValuePtr<FGameplayTag>(CDO);
				if (Tag && Tag->IsValid())
				{
					AllPaths.AddUnique({ Tag->GetTagName(), *Tag });
				}
			}
		}

		// ── Source 3: Virtual GetPossibleOutcomes (programmatic / legacy) ──
		// Returns FGameplayTags; always carries a valid Outcome tag
		for (const FGameplayTag& Tag : CDO->GetPossibleOutcomes())
		{
			if (Tag.IsValid())
			{
				AllPaths.AddUnique({ Tag.GetTagName(), Tag });
			}
		}
	}

	if (AllPaths.Num() > 0)
	{
		// Deterministic pin order regardless of discovery source - prevents pin shuffling across rebuilds
		AllPaths.Sort([](const FObjectivePathDescriptor& A, const FObjectivePathDescriptor& B)
		{
			return A.Identity.LexicalLess(B.Identity);
		});

		UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("DiscoverObjectivePaths: Found %d path(s) for %s"), AllPaths.Num(), *ObjectiveClass->GetName());
	}

	return AllPaths;
}

bool FSimpleQuestEditorUtilities::IsReservedTagRenameSource(FName Tag)
{
	const UGameplayTagsSettings* Settings = GetDefault<UGameplayTagsSettings>();
	return Settings->GameplayTagRedirects.ContainsByPredicate([Tag](const auto& Redirect) { return Redirect.OldTagName == Tag; })
		|| ISimpleQuestEditorModule::Get().HasPendingTagRenameSource(Tag);
}

FName FSimpleQuestEditorUtilities::MakeAuthoredNodeTagName(const UQuestlineNode_ContentBase& Node, const FString& ProposedLabel,
	const UQuestlineGraph* SourceAsset)
{
	const FString NodeLabel = SanitizeQuestlineTagSegment(ProposedLabel);
	UEdGraph* CurrentGraph = Node.GetGraph();
	if (NodeLabel.IsEmpty() || !CurrentGraph) return NAME_None;

	TArray<FString> Segments{NodeLabel};
	UObject* Outer = CurrentGraph->GetOuter();
	while (const UQuestlineNode_Quest* Container = Cast<UQuestlineNode_Quest>(Outer))
	{
		const FString Segment = SanitizeQuestlineTagSegment(Container->GetNodeTitle(ENodeTitleType::FullTitle).ToString());
		if (Segment.IsEmpty() || !Container->GetGraph()) return NAME_None;
		Segments.Insert(Segment, 0);
		Outer = Container->GetGraph()->GetOuter();
	}

	const UQuestlineGraph* Asset = SourceAsset ? SourceAsset : Cast<UQuestlineGraph>(Outer);
	if (!Asset) return NAME_None;
	const FString Segment = SanitizeQuestlineTagSegment(Asset->GetEffectiveID());
	return Segment.IsEmpty() ? NAME_None : FQuestTagComposer::MakeIdentityTag(Segment, Segments);
}

FGameplayTag FSimpleQuestEditorUtilities::ReconstructNodeTagInternal(const UQuestlineNode_ContentBase* ContentNode)
{
	if (!ContentNode) return FGameplayTag();
	return FGameplayTag::RequestGameplayTag(MakeAuthoredNodeTagName(*ContentNode,
		ContentNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString()), false);
}

FGameplayTag FSimpleQuestEditorUtilities::ReconstructStepTag(const UQuestlineNode_Step* StepNode)
{
	return ReconstructNodeTagInternal(StepNode);
}

FGameplayTag FSimpleQuestEditorUtilities::ReconstructParentQuestTag(const UQuestlineNode_Step* StepNode)
{
	if (!StepNode) return FGameplayTag();

	UEdGraph* StepGraph = StepNode->GetGraph();
	if (!StepGraph) return FGameplayTag();

	// The step must be inside a quest's inner graph for there to be a parent quest
	UQuestlineNode_Quest* ParentQuest = Cast<UQuestlineNode_Quest>(StepGraph->GetOuter());
	return ReconstructNodeTagInternal(ParentQuest);
}

TArray<FString> FSimpleQuestEditorUtilities::FindActorNamesWatchingTag(const FGameplayTag& StepTag)
{
	TArray<FString> Names;
	if (!StepTag.IsValid() || !GEditor) return Names;

	for (const FWorldContext& Context : GEditor->GetWorldContexts())
	{
		UWorld* World = Context.World();
		if (!World || Context.WorldType != EWorldType::Editor) continue;

		for (TActorIterator<AActor> It(World); It; ++It)
		{
			if (const UQuestTriggerComponent* Comp = It->FindComponentByClass<UQuestTriggerComponent>())
			{
				if (Comp->GetStepTagsToTrigger().HasTagExact(StepTag))
				{
					Names.Add(It->GetActorLabel());
				}
			}
		}
	}

	Names.Sort();
	return Names;
}

TArray<FString> FSimpleQuestEditorUtilities::FindActorNamesGivingTag(const FGameplayTag& QuestTag)
{
	TArray<FString> Names;
	if (!QuestTag.IsValid() || !GEditor) return Names;

	for (const FWorldContext& Context : GEditor->GetWorldContexts())
	{
		UWorld* World = Context.World();
		if (!World || Context.WorldType != EWorldType::Editor) continue;

		for (TActorIterator<AActor> It(World); It; ++It)
		{
			if (const UQuestGiverComponent* Comp = It->FindComponentByClass<UQuestGiverComponent>())
			{
				if (Comp->GetQuestTagsToGive().HasTagExact(QuestTag))
				{
					Names.Add(It->GetActorLabel());
				}
			}
		}
	}

	Names.Sort();
	return Names;
}

TArray<FSimpleQuestEditorUtilities::FQuestContextualActor> FSimpleQuestEditorUtilities::CollectContextualActorEntries(
	const UQuestlineNode_ContentBase* ContentNode,
	TFunctionRef<TArray<FString>(const FGameplayTag&)> TagToActorNames,
	const TCHAR* LogLabel)
{
	TArray<FQuestContextualActor> Result;
	const TArray<FQuestContextualTagMatch> Matches = CollectContextualTagMatchesForEditorNode(ContentNode);

	for (const FQuestContextualTagMatch& Match : Matches)
	{
		for (const FString& ActorName : TagToActorNames(Match.Tag))
		{
			FQuestContextualActor Entry;
			Entry.ActorName = ActorName;
			Entry.OuterAssetDisplayName = Match.ParentAssetDisplayName;
			Result.Add(Entry);
		}
	}

	// Sort + dedupe on (Outer, Actor).
	Result.Sort([](const FQuestContextualActor& A, const FQuestContextualActor& B)
	{
		const int32 Cmp = A.OuterAssetDisplayName.ToString().Compare(B.OuterAssetDisplayName.ToString());
		if (Cmp != 0) return Cmp < 0;
		return A.ActorName < B.ActorName;
	});
	for (int32 i = Result.Num() - 1; i > 0; --i)
	{
		if (Result[i].ActorName == Result[i - 1].ActorName
			&& Result[i].OuterAssetDisplayName.ToString() == Result[i - 1].OuterAssetDisplayName.ToString())
		{
			Result.RemoveAt(i, 1, EAllowShrinking::No);
		}
	}

	UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("%s: Node '%s' - %d contextual match(es) across OUTER assets"),
		LogLabel, *ContentNode->NodeLabel.ToString(), Result.Num());

	return Result;
}

TArray<FSimpleQuestEditorUtilities::FQuestContextualActor> FSimpleQuestEditorUtilities::FindContextualGiversForNode(const UQuestlineNode_ContentBase* ContentNode)
{
	return CollectContextualActorEntries(ContentNode, &FindActorNamesGivingTag, TEXT("FindContextualGiversForNode"));
}

TArray<FGameplayTag> FSimpleQuestEditorUtilities::CollectContextualNodeTagsForEditorNode(const UQuestlineNode_ContentBase* ContentNode)
{
	TArray<FGameplayTag> Result;
	for (const FQuestContextualTagMatch& Match : CollectContextualTagMatchesForEditorNode(ContentNode))
	{
		Result.AddUnique(Match.Tag);
	}
	return Result;
}

TArray<FSimpleQuestEditorUtilities::FQuestContextualActor> FSimpleQuestEditorUtilities::FindContextualObserversForNode(const UQuestlineNode_ContentBase* ContentNode)
{
	return CollectContextualActorEntries(ContentNode, &FindActorNamesWatchingTag, TEXT("FindContextualObserversForNode"));
}

namespace
{
	void RecordTagReferenceUndo(UObject& Object);

	struct FTagReferenceLocation
	{
		FName Row;
		FSoftObjectPath RowType;
		struct FSegment { FName Name; int32 Index; };
		TArray<FSegment, TInlineAllocator<4>> Fields;

		const FProperty* Resolve(UObject& Owner, void*& Address) const
		{
			const UStruct* Layout = Owner.GetClass();
			Address = &Owner;
			if (!Row.IsNone())
			{
				auto* Table = Cast<UDataTable>(&Owner);
				const UScriptStruct* Struct = Table ? Table->GetRowStruct() : nullptr;
				if (!Struct || FSoftObjectPath(Struct) != RowType) return nullptr;
				Address = Table->GetRowMap().FindRef(Row);
				if (!Address) return nullptr;
				Layout = Struct;
			}
			for (int32 Index = 0; Index < Fields.Num(); ++Index)
			{
				const FProperty* Property = FindFProperty<FProperty>(Layout, Fields[Index].Name);
				if (!Property || Fields[Index].Index >= Property->ArrayDim) return nullptr;
				Address = Property->ContainerPtrToValuePtr<void>(Address, Fields[Index].Index);
				if (Index == Fields.Num() - 1) return Property;
				const auto* StructProperty = CastField<FStructProperty>(Property);
				if (!StructProperty) return nullptr;
				Layout = StructProperty->Struct;
			}
			return nullptr;
		}
	};

	void NotifyTagRowsChanged(UDataTable& Table)
	{
		Table.HandleDataTableChanged(NAME_None);
		FDataTableEditorUtils::BroadcastPostChange(&Table, FDataTableEditorUtils::EDataTableChangeInfo::RowList);
	}

	int32 ApplyTagRenamesToLoadedConsumers(const TMap<FName, FName>& Renames)
	{
		const int32 UpdatedActors = FSimpleQuestEditorUtilities::ApplyTagRenamesToLoadedWorlds(Renames);
		FSimpleQuestEditorUtilities::ApplyTagRenamesToLoadedBlueprintCDOs(Renames);
		FSimpleQuestEditorUtilities::ApplyTagRenamesToLoadedAssets(Renames);
		return UpdatedActors;
	}

	using FRevertTagReference = TFunction<bool(const FProperty&, void*, const TMap<FName, FName>&,
		const TMap<FName, FName>&, TFunctionRef<void()>)>;

	void CommitReflectedTagEdits(UObject& Owner)
	{
		if (auto* Giver = Cast<UQuestGiverComponent>(&Owner)) Giver->CommitOfferIndexEdit();
	}

	struct FTagReferenceJournal
	{
		struct FFieldChange
		{
			FTagReferenceLocation Location;
			FRevertTagReference Revert;
		};

		TMap<UE::Transaction::FPersistentObjectRef, TArray<FFieldChange>> Objects;
		// The first observation of each consumer belongs to the original edit. Never infer it from
		// a later value: an author can independently add the destination while the INI is locked.
		TSet<FSoftObjectPath> Consumers;
		TMap<FName, FName> Planned;
		TMap<FName, FName> Published;
		TMap<FName, FName> Active;
		bool bPlanning = false;

		void Plan(const TMap<FName, FName>& Renames);
		int32 Publish(const TMap<FName, FName>& Renames);
		void Restore(const TMap<FName, FName>& Accepted, bool bRedo);
		int32 Apply(const TMap<FName, FName>& Delta);

		void AddReferencedObjects(FReferenceCollector& Collector)
		{
			for (auto& Entry : Objects) Entry.Key.AddReferencedObjects(Collector);
		}

		void RevertTo(const TMap<FName, FName>& Retained)
		{
			for (const auto& [Reference, Fields] : Objects)
			{
				UObject* Owner = Reference.Get();
				if (!IsValid(Owner)) continue;
				auto* Table = Cast<UDataTable>(Owner);
				bool bRowsChanging = false;
				bool bChanged = false;
				for (int32 Index = 0; Index < Fields.Num(); ++Index)
				{
					const auto& Change = Fields[Fields.Num() - 1 - Index];
					void* Address = nullptr;
					const FProperty* Property = Change.Location.Resolve(*Owner, Address);
					if (!Property) continue;
					const auto BeforeWrite = [&]
					{
						if (!bChanged) Owner->PreEditUndo();
						if (Table && !bRowsChanging && !Change.Location.Row.IsNone())
						{
							bRowsChanging = true;
							FDataTableEditorUtils::BroadcastPreChange(Table, FDataTableEditorUtils::EDataTableChangeInfo::RowList);
						}
					};
					bChanged |= Change.Revert(*Property, Address, Active, Retained, BeforeWrite);
				}
				if (!bChanged) continue;
				CommitReflectedTagEdits(*Owner);
				Owner->GetPackage()->SetDirtyFlag(true);
				Owner->PostEditUndo();
				if (bRowsChanging) NotifyTagRowsChanged(*Table);
			}
		}
	};

	FTagReferenceJournal* CapturingDeferredTagReferences = nullptr;

	void FTagReferenceJournal::Plan(const TMap<FName, FName>& Renames)
	{
		TMap<FName, FName> NewSources;
		for (const auto& [Old, New] : Renames)
			if (!Planned.Contains(Old) && !Published.Contains(Old)) NewSources.Add(Old, New);
		if (NewSources.IsEmpty()) return;
		Planned.Append(NewSources);
		const TGuardValue<bool> Planning(bPlanning, true);
		const TGuardValue<FTagReferenceJournal*> Capture(CapturingDeferredTagReferences, this);
		ApplyTagRenamesToLoadedConsumers(NewSources);
	}

	int32 FTagReferenceJournal::Apply(const TMap<FName, FName>& Delta)
	{
		if (Delta.IsEmpty()) return 0;
		// The originating transaction already owns its before-images. A retry must not become
		// part of whichever unrelated command happens to have opened the INI again.
		const TGuardValue<ITransaction*> OutsideNativeUndo(GUndo, nullptr);
		const TGuardValue<FTagReferenceJournal*> Capture(CapturingDeferredTagReferences, this);
		const int32 Updated = ApplyTagRenamesToLoadedConsumers(Delta);
		// A component created after planning first participates here. Preserve its before-image only once.
		for (const auto& Pair : Objects)
			if (auto* Original = Pair.Key.Get()) Consumers.Add(FSoftObjectPath(Original));
		Active.Append(Delta);
		return Updated;
	}

	int32 FTagReferenceJournal::Publish(const TMap<FName, FName>& Renames)
	{
		Plan(Renames);
		TMap<FName, FName> Delta;
		for (const auto& [Old, New] : Renames)
		{
			Planned.Remove(Old);
			Published.Add(Old, New);
			if (Active.FindRef(Old) != New) Delta.Add(Old, New);
		}
		return Apply(Delta);
	}

	void FTagReferenceJournal::Restore(const TMap<FName, FName>& Accepted, bool bRedo)
	{
		if (bRedo)
		{
			TMap<FName, FName> Delta;
			for (const auto& [Old, New] : Published)
				if (Accepted.Contains(Old) && !Active.Contains(Old)) Delta.Add(Old, New);
			Apply(Delta);
			return;
		}
		auto Retained = Active;
		for (const auto& Entry : Accepted) Retained.Remove(Entry.Key);
		if (Active.Num() == Retained.Num()) return;
		RevertTo(Retained);
		Active = MoveTemp(Retained);
	}

	bool IsPlanningTagRenames()
	{
		return CapturingDeferredTagReferences && CapturingDeferredTagReferences->bPlanning;
	}

	void RememberOriginalTagConsumer(UObject& Owner)
	{
		if (IsPlanningTagRenames()) CapturingDeferredTagReferences->Consumers.Add(FSoftObjectPath(&Owner));
	}

	void RecordDeferredTagReference(UObject& Owner, const FTagReferenceLocation& Location, FRevertTagReference Revert)
	{
		if (!IsPlanningTagRenames())
		{
			RecordTagReferenceUndo(Owner);
			if (CapturingDeferredTagReferences->Consumers.Contains(FSoftObjectPath(&Owner))) return;
		}
		CapturingDeferredTagReferences->Objects.FindOrAdd(UE::Transaction::FPersistentObjectRef(&Owner)).Add({Location, MoveTemp(Revert)});
	}

	template <typename ValueType>
	ValueType* GetTagField(const FProperty& Property, void* Address)
	{
		const auto* Struct = CastField<FStructProperty>(&Property);
		return Struct && Struct->Struct == ValueType::StaticStruct() ? static_cast<ValueType*>(Address) : nullptr;
	}

	FName GetLoadedTagName(FName SavedTag);

	// A destination need not exist in the tag tree when a consumer first opens.
	// Compare names throughout replay. Recover concrete tags from the actual field or its before-image.
	using FTagMoves = TMap<FGameplayTag, FName>;

	FRevertTagReference MakeTagContainerUndo(const FGameplayTagContainer& Before, FTagMoves Moves)
	{
		return [OriginalOrder = Before.GetGameplayTagArray(), Moves = MoveTemp(Moves)](
			const FProperty& Field, void* Address, const TMap<FName, FName>& Published,
			const TMap<FName, FName>& Retained, TFunctionRef<void()> Notify)
		{
			auto* Tags = GetTagField<FGameplayTagContainer>(Field, Address);
			if (!Tags) return false;
			TMap<FName, FGameplayTag> Values;
			for (auto Tag : *Tags) Values.Add(Tag.GetTagName(), Tag);

			TArray<FName> Expected, Desired;
			TSet<FName> Affected;
			for (const FGameplayTag Tag : OriginalOrder)
			{
				const FName Old = Tag.GetTagName();
				const FName* Move = Moves.Find(Tag);
				if (Move && Published.FindRef(Old) == *Move)
				{
					Expected.AddUnique(*Move);
					const bool bUndo = !Retained.Contains(Old);
					Desired.AddUnique(bUndo ? Old : *Move);
					if (bUndo)
					{
						Affected.Add(Old);
						Affected.Add(*Move);
					}
				}
				else
				{
					// A different edit may have renamed the neighbouring key since planning.
					const FName Anchor = Values.Contains(Old) ? Old : GetLoadedTagName(Old);
					Expected.AddUnique(Anchor);
					Desired.AddUnique(Anchor);
				}
			}
			if (Expected == Desired) return false;
			for (const FName Name : Desired)
				if (!Expected.Contains(Name) && Values.Contains(Name)) return false;
			for (const FName Name : Expected)
				if (Affected.Contains(Name) && !Values.Contains(Name)) return false;

			TArray<FGameplayTag> Restored = Tags->GetGameplayTagArray();
			Restored.RemoveAll([&](FGameplayTag Tag) { return Affected.Contains(Tag.GetTagName()); });
			for (const auto Tag : OriginalOrder) Values.FindOrAdd(Tag.GetTagName(), Tag);
			int32 InsertBefore = Restored.Num();
			for (int32 Index = Desired.Num() - 1; Index >= 0; --Index)
			{
				const FName Name = Desired[Index];
				const FGameplayTag* Value = Values.Find(Name);
				if (!Value) continue;
				if (Affected.Contains(Name)) Restored.Insert(*Value, InsertBefore);
				else if (const int32 Current = Restored.Find(*Value); Current != INDEX_NONE) InsertBefore = Current;
			}
			if (Restored == Tags->GetGameplayTagArray()) return false;
			Notify();
			Tags->Reset(Restored.Num());
			for (auto Tag : Restored) Tags->AddTag(Tag);
			return true;
		};
	}

	const FMapProperty* GetTagKeyedMap(const FProperty* Field)
	{
		const auto* Property = CastField<FMapProperty>(Field);
		const auto* Key = Property ? CastField<FStructProperty>(Property->KeyProp) : nullptr;
		return Key && Key->Struct == FGameplayTag::StaticStruct() ? Property : nullptr;
	}

	TMap<FGameplayTag, int32> IndexTagMap(FScriptMapHelper& Map)
	{
		TMap<FGameplayTag, int32> Keys;
		Keys.Reserve(Map.Num());
		for (int32 Index = 0; Index < Map.GetMaxIndex(); ++Index)
		{
			if (Map.IsValidIndex(Index)) Keys.Add(*reinterpret_cast<const FGameplayTag*>(Map.GetKeyPtr(Index)), Index);
		}
		return Keys;
	}

	void SetTagMapKeys(FScriptMapHelper& Map, const TMap<int32, FGameplayTag>& Keys)
	{
		for (const auto& [Index, Key] : Keys) *reinterpret_cast<FGameplayTag*>(Map.GetKeyPtr(Index)) = Key;
		Map.Rehash();
	}

	int32 ApplyObserverTagRenames(USimpleCoreObserverComponent& Observer, const TMap<FName, FName>& Renames)
	{
		if (!CapturingDeferredTagReferences) return Observer.ApplyTagRenames(Renames);
		const bool bPlanning = IsPlanningTagRenames();
		RememberOriginalTagConsumer(Observer);
		struct FMapChanges
		{
			FName Name;
			TSet<FName> ExpectedKeys;
			FTagMoves Moves;
		};
		TArray<FMapChanges, TInlineAllocator<2>> Changes;
		// Keep the virtual migration as the authoring entry point. A subclass may own additional reflected maps.
		for (TFieldIterator<FMapProperty> It(Observer.GetClass()); It; ++It)
		{
			const auto* Property = GetTagKeyedMap(*It);
			if (!Property) continue;
			FScriptMapHelper Map(Property, Property->ContainerPtrToValuePtr<void>(&Observer));
			FMapChanges Plan{Property->GetFName()};
			for (const auto& Entry : IndexTagMap(Map))
			{
				const FGameplayTag Old = Entry.Key;
				const FName* NewName = Renames.Find(Old.GetTagName());
				const FName Target = NewName ? *NewName : Old.GetTagName();
				if (Target != Old.GetTagName()) Plan.Moves.Add(Old, Target);
				Plan.ExpectedKeys.Add(Target);
			}
			if (!Plan.Moves.IsEmpty() && Plan.ExpectedKeys.Num() == Map.Num()) Changes.Add(MoveTemp(Plan));
		}

		const int32 Swaps = bPlanning ? 0 : Observer.ApplyTagRenames(Renames);
		if (!bPlanning && Swaps == 0) return 0;
		for (auto& Change : Changes)
		{
			if (!bPlanning)
			{
				const auto* Property = GetTagKeyedMap(FindFProperty<FProperty>(Observer.GetClass(), Change.Name));
				if (!Property) continue;
				FScriptMapHelper Updated(Property, Property->ContainerPtrToValuePtr<void>(&Observer));
				if (Updated.Num() != Change.ExpectedKeys.Num()) continue;
				const auto UpdatedKeys = IndexTagMap(Updated);
				bool bMatches = true;
				for (const auto& Key : UpdatedKeys) bMatches &= Change.ExpectedKeys.Contains(Key.Key.GetTagName());
				if (!bMatches) continue;
			}

			FTagReferenceLocation Location;
			Location.Fields.Add({Change.Name, 0});
			RecordDeferredTagReference(Observer, Location, [Moves = MoveTemp(Change.Moves)](
				const FProperty& Field, void* Address, const TMap<FName, FName>& Published,
				const TMap<FName, FName>& Retained, TFunctionRef<void()> BeforeWrite)
			{
				const auto* MapProperty = GetTagKeyedMap(&Field);
				if (!MapProperty) return false;
				FScriptMapHelper Live(MapProperty, Address);
				TMap<FName, int32> Existing;
				for (const auto& Entry : IndexTagMap(Live)) Existing.Add(Entry.Key.GetTagName(), Entry.Value);
				TMap<int32, FGameplayTag> NewByIndex;
				for (const auto& [Old, New] : Moves)
				{
					if (Published.FindRef(Old.GetTagName()) != New || Retained.Contains(Old.GetTagName())) continue;
					const int32* Index = Existing.Find(New);
					if (!Index) return false;
					NewByIndex.Add(*Index, Old);
				}
				if (NewByIndex.IsEmpty()) return false;
				for (const auto& Entry : NewByIndex)
				{
					const int32* Occupant = Existing.Find(Entry.Value.GetTagName());
					if (Occupant && !NewByIndex.Contains(*Occupant)) return false;
				}
				BeforeWrite();
				SetTagMapKeys(Live, NewByIndex);
				return true;
			});
		}
		return Swaps;
	}

	// Recursive struct-layout walk. Handles FGameplayTag and FGameplayTagContainer at any depth - recurses into
	// nested USTRUCT fields so adopter types with embedded structs get covered without per-class hooks. Cycle-free
	// because UE forbids by-value struct self-references (a struct can't contain itself; pointers go through
	// FObjectProperty, not FStructProperty, and we don't iterate those).
	int32 ApplyTagRenamesToStructLayout(UObject& Owner, const UStruct* Struct, void* ContainerPtr,
		const TMap<FName, FName>& Renames, TFunctionRef<void()> BeforeWrite, FTagReferenceLocation* Location)
	{
		if (!Struct || !ContainerPtr) return 0;

		const bool bPlanning = IsPlanningTagRenames();
		int32 Swaps = 0;
		for (TFieldIterator<FStructProperty> PropIt(Struct); PropIt; ++PropIt)
		{
			FStructProperty* StructProp = *PropIt;
			for (int32 Element = 0; Element < StructProp->ArrayDim; ++Element)
			{
				if (Location) Location->Fields.Add({StructProp->GetFName(), Element});

				if (StructProp->Struct == FGameplayTag::StaticStruct())
				{
					FGameplayTag* TagPtr = StructProp->ContainerPtrToValuePtr<FGameplayTag>(ContainerPtr, Element);
					if (const FName* NewName = Renames.Find(TagPtr->GetTagName()))
					{
						const FGameplayTag Old = *TagPtr;
						const FGameplayTag New = FGameplayTag::RequestGameplayTag(*NewName, false);
						if (Location && Old != New)
						{
							RecordDeferredTagReference(Owner, *Location, [Old, Destination = *NewName](
								const FProperty& Field, void* Address, const TMap<FName, FName>& Published,
								const TMap<FName, FName>& Retained, TFunctionRef<void()> Notify)
							{
								auto* Tag = GetTagField<FGameplayTag>(Field, Address);
								const FName Source = Old.GetTagName();
								if (!Tag || Tag->GetTagName() != Destination || Published.FindRef(Source) != Destination || Retained.Contains(Source)) return false;
								Notify();
								*Tag = Old;
								return true;
							});
						}
						if (!bPlanning)
						{
							BeforeWrite();
							*TagPtr = New;
							++Swaps;
						}
					}
				}
				else if (StructProp->Struct == FGameplayTagContainer::StaticStruct())
				{
					FGameplayTagContainer* ContainerProp = StructProp->ContainerPtrToValuePtr<FGameplayTagContainer>(ContainerPtr, Element);
					FGameplayTagContainer Rebuilt;
					FTagMoves Moves;
					bool bAnyChanges = false;
					for (FGameplayTag Tag : *ContainerProp)
					{
						if (const FName* NewName = Renames.Find(Tag.GetTagName()))
						{
							const FGameplayTag New = FGameplayTag::RequestGameplayTag(*NewName, false);
							if (Location && New != Tag) Moves.Add(Tag, *NewName);
							Tag = New;
							bAnyChanges = true;
						}
						Rebuilt.AddTag(Tag);
					}
					if (!Moves.IsEmpty() && (bPlanning || ContainerProp->GetGameplayTagArray() != Rebuilt.GetGameplayTagArray()))
					{
						RecordDeferredTagReference(Owner, *Location, MakeTagContainerUndo(*ContainerProp, MoveTemp(Moves)));
					}
					if (bAnyChanges && !bPlanning)
					{
						BeforeWrite();
						*ContainerProp = Rebuilt;
						++Swaps;
					}
				}
				else
				{
					// Recurse into nested USTRUCTs. Adopter assets with FGameplayTag fields inside their own struct types
					// get covered without per-class wiring.
					void* NestedPtr = StructProp->ContainerPtrToValuePtr<void>(ContainerPtr, Element);
					Swaps += ApplyTagRenamesToStructLayout(Owner, StructProp->Struct, NestedPtr, Renames, BeforeWrite, Location);
				}
				if (Location) Location->Fields.Pop(EAllowShrinking::No);
			}
		}
		return Swaps;
	}
}

int32 FSimpleQuestEditorUtilities::ApplyTagRenamesToObject(UObject* Object, const TMap<FName, FName>& Renames)
{
	if (!Object || Renames.Num() == 0) return 0;
	if (Object->GetPackage()->HasAnyPackageFlags(PKG_ForDiffing | PKG_PlayInEditor)) return 0;

	RememberOriginalTagConsumer(*Object);
	bool bRecorded = false;
	const auto RecordObject = [Object, &bRecorded]
	{
		if (bRecorded) return;
		bRecorded = true;
		// A loaded asset can be edited in memory without having opened its editor. Record actual writes in UE Undo.
		if (GUndo || CapturingDeferredTagReferences) Object->SetFlags(RF_Transactional);
		if (Object->Modify(false)) RecordTagReferenceUndo(*Object);
	};
	FTagReferenceLocation Location;
	FTagReferenceLocation* Capture = CapturingDeferredTagReferences ? &Location : nullptr;
	int32 Swaps = ApplyTagRenamesToStructLayout(*Object, Object->GetClass(), Object, Renames, RecordObject, Capture);
	if (Swaps) CommitReflectedTagEdits(*Object);

	// UDataTable special case: rows live in TMap<FName, uint8*> RowMap with layout described by RowStruct. The
	// struct-layout walk above only sees UDataTable's own UPROPERTYs, not the row data behind the map. Walk each
	// row's struct interior explicitly.
	if (UDataTable* DataTable = Cast<UDataTable>(Object))
	{
		if (const UScriptStruct* RowStruct = DataTable->RowStruct)
		{
			bool bRowsChanging = false;
			const auto RecordRows = [&]
			{
				if (bRowsChanging) return;
				bRowsChanging = true;
				FDataTableEditorUtils::BroadcastPreChange(DataTable, FDataTableEditorUtils::EDataTableChangeInfo::RowList);
				RecordObject();
			};
			int32 RowSwaps = 0;
			for (const TPair<FName, uint8*>& RowPair : DataTable->GetRowMap())
			{
				if (RowPair.Value)
				{
					if (Capture)
					{
						Location.Row = RowPair.Key;
						Location.RowType = FSoftObjectPath(RowStruct);
					}
					RowSwaps += ApplyTagRenamesToStructLayout(*Object, RowStruct, RowPair.Value, Renames, RecordRows, Capture);
				}
			}
			if (RowSwaps > 0)
			{
				// Two-stage notification. UDataTable::HandleDataTableChanged broadcasts the table's own OnDataTableChanged
				// delegate (consumers that watch the asset directly); FDataTableEditorUtils::BroadcastPostChange fires the
				// editor-side OnPostDataTableChange that the FDataTableEditor widget subscribes to for its row-list view
				// refresh. Without the second one, the row detail editor refreshes but the row grid stays stale until
				// close + reopen.
				NotifyTagRowsChanged(*DataTable);
			}
			Swaps += RowSwaps;
		}
	}

	return Swaps;
}

namespace
{
	int32 ApplyTagRenamesToComponent(UActorComponent& Component, const TMap<FName, FName>& Renames)
	{
		int32 Swaps = FSimpleQuestEditorUtilities::ApplyTagRenamesToObject(&Component, Renames);
		if (auto* Observer = Cast<USimpleCoreObserverComponent>(&Component)) Swaps += ApplyObserverTagRenames(*Observer, Renames);
		return Swaps;
	}

	int32 ApplyTagRenamesToWorld(UWorld* World, const TMap<FName, FName>& Renames)
	{
		if (!World || !World->PersistentLevel) return 0;
		RememberOriginalTagConsumer(*World);
		int32 ModifiedActors = 0;
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			AActor* Actor = *It;
			int32 ActorSwapCount = 0;

			// Actor-level FGameplayTag UPROPERTYs (adopter use case where the tag field lives directly on the actor
			// rather than on a component). Reflection sweep covers the generic case.
			const int32 ActorLevelSwaps = FSimpleQuestEditorUtilities::ApplyTagRenamesToObject(Actor, Renames);
			if (ActorLevelSwaps > 0)
			{
				ActorSwapCount += ActorLevelSwaps;
				UE_LOG(LogSimpleQuestCompiler, Log, TEXT("  Tag rename: %s on '%s' - %d tag(s) updated (actor-level field)"),
					*Actor->GetClass()->GetName(), *Actor->GetActorLabel(), ActorLevelSwaps);
			}

			// Walk every component (not just USimpleCoreObserverComponent subclasses). The reflection sweep handles adopter
			// custom components that hold FGameplayTag UPROPERTYs without needing to derive from our base class. For
			// USimpleCoreObserverComponent subclasses, the virtual ApplyTagRenames adds any specialty handling reflection can't
			// cover (Observer's TMap<FGameplayTag, ...>::Keys is the canonical specialty case).
			TInlineComponentArray<UActorComponent*> AllComponents;
			Actor->GetComponents(AllComponents);

			for (UActorComponent* Comp : AllComponents)
			{
				if (!Comp) continue;

				const int32 CompSwaps = ApplyTagRenamesToComponent(*Comp, Renames);

				if (CompSwaps > 0)
				{
					ActorSwapCount += CompSwaps;
					UE_LOG(LogSimpleQuestCompiler, Log, TEXT("  Tag rename: %s on '%s' - %d tag(s) updated"),
						*Comp->GetClass()->GetName(), *Actor->GetActorLabel(), CompSwaps);
				}
			}

			if (ActorSwapCount > 0)
			{
				Actor->MarkPackageDirty();
				++ModifiedActors;
			}
		}
		return ModifiedActors;
	}

	int32 ApplyTagRenamesToBlueprint(UBlueprint& Blueprint, const TMap<FName, FName>& Renames);
}

int32 FSimpleQuestEditorUtilities::ApplyTagRenamesToLoadedWorlds(const TMap<FName, FName>& Renames)
{
	if (Renames.IsEmpty() || !GEditor) return 0;
	int32 ModifiedActors = 0;
	for (const FWorldContext& Context : GEditor->GetWorldContexts())
	{
		if (Context.WorldType == EWorldType::Editor) ModifiedActors += ApplyTagRenamesToWorld(Context.World(), Renames);
	}
	return ModifiedActors;
}

int32 FSimpleQuestEditorUtilities::WriteGameplayTagRedirects(const TMap<FName, FName>& Renames)
{
	int32 Added = 0;
	TryWriteGameplayTagRedirects(Renames, Added);
	return Added;
}

struct FTagReferencePackageRevision
{
	FString Filename;
	bool bSaveSucceeded = false;

	~FTagReferencePackageRevision()
	{
		if (!Filename.IsEmpty()) IFileManager::Get().Delete(*Filename);
	}
};

struct FRedirectOwner
{
	FSoftObjectPath Graph;
	FGuid Placement;
};

struct FQuestTagRedirectTransaction
{
	// A batch can publish several graphs. Names (including intermediate ones) need not
	// survive the next Undo, but the placement within its owning asset stays the same.
	TMap<FName, FRedirectOwner> Owners;
	FGuid NativeTransactionId;
	TMap<FName, FName> Before;
	TMap<FName, FName> After;
	FTagReferenceJournal References;
	TMap<FName, TSharedPtr<FTagReferencePackageRevision>> PackageRevisions;
	TSet<TWeakObjectPtr<UObject>> RecordedReferences;
	TSet<TWeakObjectPtr<UObject>> ResidentAssets;
	bool bApplied = true;
};

namespace
{
	struct FRestoredTagLoad
	{
		TSharedRef<FQuestTagRedirectTransaction> Transaction;
		TMap<FName, FName> PreviousBySource;

		bool Owns(UObject& Asset, UObject& Value) const
		{
			return Transaction->ResidentAssets.Contains(&Asset) || Transaction->RecordedReferences.Contains(&Value);
		}
	};

	TArray<FRestoredTagLoad> RestoredTagLoads;
	TArray<TWeakPtr<FQuestTagRedirectTransaction>> TagRedirectHistory;
	FQuestTagRedirectTransaction* CapturingTagReferenceUndo = nullptr;

	void RecordTagReferenceUndo(UObject& Object)
	{
		if (CapturingTagReferenceUndo) CapturingTagReferenceUndo->RecordedReferences.Add(&Object);
	}

	void CollectActorBlueprintComponents(UBlueprintGeneratedClass& BlueprintClass, const AActor* DefaultActor,
		TArray<UActorComponent*>& Components);

	struct FTagLoadChanges
	{
		TMap<FName, TSet<FName>> PreviousByCurrent;

		bool Changed(FGameplayTag Previous, FGameplayTag Current) const
		{
			const auto* Sources = PreviousByCurrent.Find(Current.GetTagName());
			return Previous != Current && Sources && Sources->Contains(Previous.GetTagName());
		}

		bool Changed(const FGameplayTagContainer& Previous, const FGameplayTagContainer& Current) const
		{
			if (Previous == Current) return false;
			for (const FGameplayTag& Tag : Previous)
			{
				if (Current.HasTagExact(Tag)) continue;
				bool bMatches = false;
				for (const FGameplayTag& Other : Current) bMatches |= Changed(Tag, Other);
				if (!bMatches) return false;
			}
			for (const FGameplayTag& Tag : Current)
			{
				if (Previous.HasTagExact(Tag)) continue;
				bool bMatches = false;
				for (const FGameplayTag& Other : Previous) bMatches |= Changed(Other, Tag);
				if (!bMatches) return false;
			}
			return true;
		}

		bool Reconcile(const UStruct& Layout, void* Data, const UStruct& SavedLayout, const void* SavedData) const
		{
			bool bChanged = false;
			for (TFieldIterator<FStructProperty> It(&Layout); It; ++It)
			{
				const FStructProperty& Field = **It;
				const auto* SavedField = FindFProperty<FStructProperty>(&SavedLayout, Field.GetFName());
				if (!SavedField || Field.ArrayDim != SavedField->ArrayDim) continue;
				for (int32 Index = 0; Index < Field.ArrayDim; ++Index)
				{
					void* Value = Field.ContainerPtrToValuePtr<void>(Data, Index);
					const void* SavedValue = SavedField->ContainerPtrToValuePtr<void>(SavedData, Index);
					if (Field.Struct == FGameplayTag::StaticStruct() && Field.Struct == SavedField->Struct)
					{
						auto& Live = *static_cast<FGameplayTag*>(Value);
						const auto& Saved = *static_cast<const FGameplayTag*>(SavedValue);
						if (Changed(Live, Saved)) { Live = Saved; bChanged = true; }
					}
					else if (Field.Struct == FGameplayTagContainer::StaticStruct() && Field.Struct == SavedField->Struct)
					{
						auto& Live = *static_cast<FGameplayTagContainer*>(Value);
						const auto& Saved = *static_cast<const FGameplayTagContainer*>(SavedValue);
						if (Changed(Live, Saved)) { Live = Saved; bChanged = true; }
					}
					else if (Field.Struct == SavedField->Struct && Field.Struct)
					{
						bChanged |= Reconcile(*Field.Struct, Value, *SavedField->Struct, SavedValue);
					}
				}
			}
			return bChanged;
		}

		bool ReconcileObserverMap(USimpleCoreObserverComponent& Live, const USimpleCoreObserverComponent& Saved,
			FName PropertyName) const
		{
			const auto* LiveProperty = GetTagKeyedMap(FindFProperty<FProperty>(Live.GetClass(), PropertyName));
			const auto* SavedProperty = GetTagKeyedMap(FindFProperty<FProperty>(Saved.GetClass(), PropertyName));
			if (!LiveProperty || !SavedProperty || !LiveProperty->SameType(SavedProperty)) return false;

			FScriptMapHelper LiveMap(LiveProperty, LiveProperty->ContainerPtrToValuePtr<void>(&Live));
			FScriptMapHelper SavedMap(SavedProperty, SavedProperty->ContainerPtrToValuePtr<void>(&Saved));
			const auto LiveKeys = IndexTagMap(LiveMap);
			TSet<FGameplayTag> SavedKeys;
			for (int32 Index = 0; Index < SavedMap.GetMaxIndex(); ++Index)
			{
				if (SavedMap.IsValidIndex(Index)) SavedKeys.Add(*reinterpret_cast<const FGameplayTag*>(SavedMap.GetKeyPtr(Index)));
			}
			TMap<int32, FGameplayTag> MissingKeys;
			for (FGameplayTag Key : SavedKeys)
			{
				if (LiveKeys.Contains(Key)) continue;
				int32 Source = INDEX_NONE;
				for (const auto& [Candidate, Index] : LiveKeys)
				{
					if (SavedKeys.Contains(Candidate) || !Changed(Candidate, Key)) continue;
					if (Source != INDEX_NONE || MissingKeys.Contains(Index)) return false;
					Source = Index;
				}
				if (Source != INDEX_NONE) MissingKeys.Add(Source, Key);
			}
			if (MissingKeys.IsEmpty()) return false;
			// Keys are matched against the saved owner. The live value at each slot retains its authored settings.
			SetTagMapKeys(LiveMap, MissingKeys);
			return true;
		}
	};

	FName GetLoadedTagName(FName SavedTag)
	{
		FGameplayTag Loaded;
		return UGameplayTagsManager::Get().ImportSingleGameplayTag(Loaded, SavedTag) ? Loaded.GetTagName() : SavedTag;
	}

	struct FTagLoadReplay
	{
		const TArray<FRestoredTagLoad>& Commands;
		TMap<FName, FName> CurrentBySource;

		FTagLoadChanges ForConsumer(UObject& Asset, UObject& Value) const
		{
			FTagLoadChanges Result;
			for (const auto& [Source, Current] : CurrentBySource)
			{
				// A later native record supersedes earlier projections of the same source. An unrelated record
				// on the same object must not suppress work from another command in this Undo.
				for (int32 Index = Commands.Num() - 1; Index >= 0; --Index)
				{
					const FRestoredTagLoad& Command = Commands[Index];
					const FName* Previous = Command.PreviousBySource.Find(Source);
					if (!Previous) continue;
					if (Command.Owns(Asset, Value)) break;
					if (*Previous != Current) Result.PreviousByCurrent.FindOrAdd(Current).Add(*Previous);
				}
			}
			return Result;
		}
	};

	UObject* GetTagAssetData(UObject* Asset)
	{
		if (const auto* Blueprint = Cast<UBlueprint>(Asset))
			return Blueprint->GeneratedClass ? Blueprint->GeneratedClass->GetDefaultObject(false) : nullptr;
		return Asset;
	}

	void AppendTagReferencingPackages(FName Tag, TSet<FName>& Packages)
	{
		TArray<FAssetIdentifier> Referencers;
		FAssetRegistryModule::GetRegistry().GetReferencers(FAssetIdentifier(FGameplayTag::StaticStruct(), Tag), Referencers,
			UE::AssetRegistry::EDependencyCategory::SearchableName);
		for (const FAssetIdentifier& Asset : Referencers)
		{
			if (!Asset.PackageName.IsNone()) Packages.Add(Asset.PackageName);
		}
	}

	void RememberResidentTagConsumers(FQuestTagRedirectTransaction& Transaction, const TMap<FName, FName>& PublishedChanges)
	{
		TSet<FName> Packages;
		for (const auto& Entry : PublishedChanges) AppendTagReferencingPackages(Entry.Key, Packages);
		for (FName Name : Packages)
		{
			UPackage* Package = FindPackage(nullptr, *Name.ToString());
			if (!Package || Package->HasAnyPackageFlags(PKG_ForDiffing | PKG_PlayInEditor)) continue;
			ForEachObjectWithOuter(Package, [&](UObject* Asset)
			{
				if (Asset->GetOuter() == Package && Asset->IsAsset()) Transaction.ResidentAssets.Add(Asset);
			});
		}
	}

	bool ReconcileBlueprintComponentTags(UBlueprint& Live, const UBlueprint& Saved, const FTagLoadReplay& Replay)
	{
		const auto CollectComponents = [](const UBlueprint& Blueprint)
		{
			TMap<FString, UActorComponent*> Templates;
			if (auto* Class = Cast<UBlueprintGeneratedClass>(Blueprint.GeneratedClass))
			{
				TArray<UActorComponent*> Components;
				CollectActorBlueprintComponents(*Class, Cast<AActor>(Class->GetDefaultObject(false)), Components);
				const UPackage* Package = Blueprint.GetPackage();
				for (UActorComponent* Component : Components)
				{
					if (Component && Component->GetPackage() == Package)
						Templates.Add(Component->GetPathName(Package), Component);
				}
			}
			return Templates;
		};
		const auto SavedComponents = CollectComponents(Saved);
		bool bChanged = false;
		for (const auto& [Path, Component] : CollectComponents(Live))
		{
			if (const auto* Original = SavedComponents.FindRef(Path))
			{
				const FTagLoadChanges Changes = Replay.ForConsumer(Live, *Component);
				if (Changes.Reconcile(*Component->GetClass(), Component, *Original->GetClass(), Original))
				{
					CommitReflectedTagEdits(*Component);
					bChanged = true;
				}
				if (auto* Observer = Cast<USimpleCoreObserverComponent>(Component))
				{
					if (const auto* SavedObserver = Cast<USimpleCoreObserverComponent>(Original))
					{
						bChanged |= Changes.ReconcileObserverMap(*Observer, *SavedObserver, TEXT("ObservedFacts"));
						bChanged |= Changes.ReconcileObserverMap(*Observer, *SavedObserver, TEXT("ObservedTags"));
					}
				}
			}
		}
		return bChanged;
	}

	void ReconcileTagLoads()
	{
		const auto Commands = MoveTemp(RestoredTagLoads);
		FTagLoadReplay Replay{Commands};
		TMap<FName, TSharedPtr<FTagReferencePackageRevision>> Revisions;
		TSet<FName> PackageNames;
		for (const FRestoredTagLoad& Command : Commands)
		{
			for (const auto& Entry : Command.PreviousBySource)
			{
				if (Replay.CurrentBySource.Contains(Entry.Key)) continue;
				Replay.CurrentBySource.Add(Entry.Key, GetLoadedTagName(Entry.Key));
				AppendTagReferencingPackages(Entry.Key, PackageNames);
			}
			for (const auto& [PackageName, Revision] : Command.Transaction->PackageRevisions)
			{
				if (!Revision->bSaveSucceeded) continue;
				// Keep the earliest preserved revision. UE traverses command records in reverse on Undo.
				if (Command.Transaction->bApplied) Revisions.FindOrAdd(PackageName, Revision);
				else Revisions.Add(PackageName, Revision);
			}
		}
		if (Replay.CurrentBySource.IsEmpty()) return;
		for (const auto& Entry : Revisions) PackageNames.Add(Entry.Key);
		for (FName PackageName : PackageNames)
		{
			const auto Revision = Revisions.FindRef(PackageName);
			UPackage* Package = FindPackage(nullptr, *PackageName.ToString());
			if (!Package && Revision) Package = LoadPackage(nullptr, *PackageName.ToString(), LOAD_None);
			if (!Package || (!Revision && !Package->IsFullyLoaded()) || Package->ContainsMap()) continue;
			// Use UE's package instancing to read the saved revision without reloading the working asset or its undo history.
			// Compare the same field in both instances, since a genuine reference to the destination must remain unchanged.
			const FPackagePath Source = Revision ? FPackagePath::FromLocalPath(Revision->Filename) : Package->GetLoadedPath();
			if (Source.IsEmpty()) continue;
			const FString SnapshotName = TEXT("/Temp/SimpleQuestTagUndo_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
			UPackage* Snapshot = CreatePackage(*SnapshotName);
			Snapshot->SetPackageFlags(PKG_ForDiffing);
			FLinkerInstancingContext Instancing;
			Instancing.AddPackageMapping(PackageName, Snapshot->GetFName());
			const uint32 Flags = LOAD_DisableCompileOnLoad | (Revision ? LOAD_ForDiff : 0u);
			Snapshot = LoadPackage(Snapshot, Source, Flags, nullptr, &Instancing);
			if (!Snapshot) continue;
			bool bChanged = false;
			TArray<UObject*> Objects;
			GetObjectsWithOuter(Package, Objects);
			for (UObject* Asset : Objects)
			{
				if (Asset->GetOuter() != Package || !Asset->IsAsset()) continue;
				UObject* SavedAsset = FindObjectFast<UObject>(Snapshot, Asset->GetFName());
				if (auto* LiveBlueprint = Cast<UBlueprint>(Asset))
				{
					if (const auto* SavedBlueprint = Cast<UBlueprint>(SavedAsset))
						bChanged |= ReconcileBlueprintComponentTags(*LiveBlueprint, *SavedBlueprint, Replay);
				}
				UObject* Live = GetTagAssetData(Asset);
				UObject* Saved = GetTagAssetData(SavedAsset);
				if (!Live || !Saved) continue;
				const FTagLoadChanges Changes = Replay.ForConsumer(*Asset, *Live);
				if (Changes.PreviousByCurrent.IsEmpty()) continue;
				if (Changes.Reconcile(*Live->GetClass(), Live, *Saved->GetClass(), Saved))
				{
					bChanged = true;
					Asset->PostEditChange();
				}
				auto* LiveTable = Cast<UDataTable>(Live);
				const auto* SavedTable = Cast<UDataTable>(Saved);
				if (!LiveTable || !SavedTable || !LiveTable->RowStruct || LiveTable->RowStruct != SavedTable->RowStruct) continue;
				bool bRowsChanged = false;
				for (const auto& [RowName, Row] : LiveTable->GetRowMap())
				{
					const uint8* SavedRow = SavedTable->GetRowMap().FindRef(RowName);
					if (Row && SavedRow) bRowsChanged |= Changes.Reconcile(*LiveTable->RowStruct, Row, *SavedTable->RowStruct, SavedRow);
				}
				if (bRowsChanged)
				{
					bChanged = true;
					LiveTable->HandleDataTableChanged(NAME_None);
					FDataTableEditorUtils::BroadcastPostChange(LiveTable, FDataTableEditorUtils::EDataTableChangeInfo::RowList);
				}
			}
			if (bChanged && Revision)
			{
				// The transaction restored content older than the last explicit save. Use the same dirty-state
				// operation as UE's transaction buffer, since MarkPackageDirty is suppressed during Undo and Redo.
				const TGuardValue<ITransaction*> OutsideTransaction(GUndo, nullptr);
				Package->SetDirtyFlag(true);
			}
			ResetLoaders(Snapshot);
			ForEachObjectWithOuter(Snapshot, [](UObject* Object) { Object->ClearFlags(RF_Standalone); });
		}
	}

	struct FUnwrittenTagRedirect
	{
		FName Expected;
		FName Desired;
		FRedirectOwner Owner;
		// Assigned only when the graph for this endpoint is committed to a package.
		FString Receipt;

		void DiscardReceipt() const
		{
			if (!Receipt.IsEmpty()) IFileManager::Get().Delete(*Receipt);
		}
	};
	TMap<FName, FUnwrittenTagRedirect> PendingUndoWrites;
	const FString TagConfigSection = TEXT("[/Script/GameplayTags.GameplayTagsSettings]");
	const FString TagRedirectPrefix = TEXT("+GameplayTagRedirects=");

	bool ParseTagRedirect(const FString& Line, FGameplayTagRedirect& Redirect)
	{
		const FString Trimmed = Line.TrimStartAndEnd();
		if (!Trimmed.StartsWith(TagRedirectPrefix)) return false;
		FOutputDeviceNull Errors;
		const auto* Type = FGameplayTagRedirect::StaticStruct();
		return Type->ImportText(*Trimmed + TagRedirectPrefix.Len(), &Redirect, nullptr, PPF_None, &Errors, Type->GetName())
			&& !Redirect.OldTagName.IsNone() && !Redirect.NewTagName.IsNone();
	}

	struct FTagRedirectConfig
	{
		const FString Path = QuestPublication::ConfigDir() / TEXT("DefaultGameplayTags.ini");
		FString Contents;
		int32 HeaderEnd = INDEX_NONE;
		int32 SectionEnd = INDEX_NONE;
		TArray<FString> SectionLines;
		TMap<FName, FName> Redirects;

		bool Read()
		{
			if (FPaths::FileExists(Path) && !FFileHelper::LoadFileToString(Contents, *Path))
			{
				UE_LOG(LogSimpleQuestCompiler, Warning, TEXT("WriteGameplayTagRedirects: failed to read '%s'"), *Path);
				return false;
			}
			const int32 HeaderStart = Contents.Find(TagConfigSection);
			if (HeaderStart == INDEX_NONE) return true;
			HeaderEnd = HeaderStart + TagConfigSection.Len();
			const int32 NextSection = Contents.Find(TEXT("\n["), ESearchCase::CaseSensitive, ESearchDir::FromStart, HeaderEnd);
			SectionEnd = NextSection == INDEX_NONE ? Contents.Len() : NextSection + 1;
			Contents.Mid(HeaderEnd, SectionEnd - HeaderEnd).ParseIntoArrayLines(SectionLines, false);
			for (const FString& Line : SectionLines)
			{
				FGameplayTagRedirect Redirect;
				if (ParseTagRedirect(Line, Redirect)) Redirects.Add(Redirect.OldTagName, Redirect.NewTagName);
			}
			return true;
		}

		bool WriteDisk(const TMap<FName, FName>& Changes) const
		{
			if (Changes.IsEmpty()) return true;
			TArray<FString> Lines;
			for (const FString& Line : SectionLines)
			{
				FGameplayTagRedirect Redirect;
				if (!ParseTagRedirect(Line, Redirect) || !Changes.Contains(Redirect.OldTagName)) Lines.Add(Line);
			}
			TArray<FName> Keys;
			Changes.GetKeys(Keys);
			Keys.Sort(FNameLexicalLess());
			for (FName Old : Keys)
			{
				const FName New = Changes.FindRef(Old);
				if (!New.IsNone())
				{
					Lines.Add(FString::Printf(TEXT("+GameplayTagRedirects=(OldTagName=\"%s\",NewTagName=\"%s\")"),
						*Old.ToString(), *New.ToString()));
				}
			}
			const FString Body = FString::Join(Lines, LINE_TERMINATOR).TrimEnd();
			FString Updated;
			if (HeaderEnd == INDEX_NONE)
			{
				Updated = Contents;
				if (!Updated.IsEmpty() && !Updated.EndsWith(TEXT("\n"))) Updated += LINE_TERMINATOR;
				Updated += TagConfigSection;
			}
			else
			{
				Updated = Contents.Left(HeaderEnd);
			}
			if (!Body.IsEmpty())
			{
				if (!Body.StartsWith(TEXT("\n")) && !Body.StartsWith(TEXT("\r"))) Updated += LINE_TERMINATOR;
				Updated += Body;
			}
			Updated += LINE_TERMINATOR;
			if (SectionEnd != INDEX_NONE) Updated += Contents.Mid(SectionEnd);

			if (!FFileHelper::SaveStringToFile(Updated, *Path))
			{
				UE_LOG(LogSimpleQuestCompiler, Warning, TEXT("WriteGameplayTagRedirects: failed to write '%s'"), *Path);
				return false;
			}
			return true;
		}

		static void RefreshSettings(const TMap<FName, FName>& Changes)
		{
			if (Changes.IsEmpty()) return;
			// Reloading the array would append +config entries again. Change only the affected keys in memory.
			auto& RedirectsInMemory = GetMutableDefault<UGameplayTagsSettings>()->GameplayTagRedirects;
			RedirectsInMemory.RemoveAll([&Changes](const FGameplayTagRedirect& Redirect) { return Changes.Contains(Redirect.OldTagName); });
			for (const auto& [Old, New] : Changes)
			{
				if (New.IsNone()) continue;
				FGameplayTagRedirect& Redirect = RedirectsInMemory.AddDefaulted_GetRef();
				Redirect.OldTagName = Old;
				Redirect.NewTagName = New;
			}
			UGameplayTagsManager::Get().EditorRefreshGameplayTagTree();
		}
	};

	class FTagRedirectChange final : public FCommandChange
	{
	public:
		explicit FTagRedirectChange(TSharedRef<FQuestTagRedirectTransaction> InChanges)
			: Changes(MoveTemp(InChanges)) {}

		void Apply(UObject*) override { Restore(Changes->Before, Changes->After, true); }
		void Revert(UObject*) override { Restore(Changes->After, Changes->Before, false); }
		FString ToString() const override { return TEXT("Update SimpleQuest GameplayTag redirects"); }
		void AddReferencedObjects(FReferenceCollector& Collector) override
		{
			Changes->References.AddReferencedObjects(Collector);
		}

	private:
		void Restore(const TMap<FName, FName>& Expected, const TMap<FName, FName>& Desired, bool bRedo)
		{
			Changes->bApplied = bRedo;
			if (Desired.IsEmpty()) return;
			FTagRedirectConfig Config;
			const bool bRead = Config.Read();
			TMap<FName, FName> LiveRedirects;
			if (!bRead)
			{
				for (const auto& Redirect : GetDefault<UGameplayTagsSettings>()->GameplayTagRedirects)
					LiveRedirects.Add(Redirect.OldTagName, Redirect.NewTagName);
			}
			TMap<FName, FName> Updates;
			TMap<FName, FName> Restored;
			TMap<FName, FName> ExpectedOnDisk;
			for (const auto& [Old, New] : Desired)
			{
				const FName Current = bRead ? Config.Redirects.FindRef(Old) : LiveRedirects.FindRef(Old);
				const FName ExpectedValue = Expected.FindRef(Old);
				const auto* Unwritten = PendingUndoWrites.Find(Old);
				const bool bContinuesPendingWrite = Unwritten && (bRead
					? Unwritten->Expected == Current && Unwritten->Desired == ExpectedValue
					: Unwritten->Desired == Current);
				if (Current == New || Current == ExpectedValue || bContinuesPendingWrite)
				{
					const FName DiskValue = !bRead && bContinuesPendingWrite ? Unwritten->Expected : Current;
					if (DiskValue != New)
					{
						ExpectedOnDisk.Add(Old, DiskValue);
						Updates.Add(Old, New);
					}
					Restored.Add(Old, New);
				}
				else
				{
					UE_LOG(LogSimpleQuestCompiler, Warning, TEXT("Cannot restore redirect '%s': it changed outside this transaction."),
						*Old.ToString());
				}
			}
			const bool bWritten = bRead && Config.WriteDisk(Updates);
			for (const auto& [Old, New] : Restored)
			{
				if (const auto* Prior = PendingUndoWrites.Find(Old)) Prior->DiscardReceipt();
				if (!bWritten && Updates.Contains(Old)) PendingUndoWrites.Add(Old, {ExpectedOnDisk.FindChecked(Old), New, Changes->Owners.FindRef(Old), {}});
				else PendingUndoWrites.Remove(Old);
			}
			// UE has already committed to undoing the asset. Keep the live tag projection consistent even if the INI
			// is temporarily read-only. The next publication retries the same compare-and-write on disk.
			if (!Restored.IsEmpty())
			{
				TMap<FName, FName> Before;
				// A predecessor can resolve differently even when only its successor's INI line changed.
				for (const auto& Redirect : GetDefault<UGameplayTagsSettings>()->GameplayTagRedirects)
					Before.FindOrAdd(Redirect.OldTagName, GetLoadedTagName(Redirect.OldTagName));
				for (const auto& Entry : Restored) Before.FindOrAdd(Entry.Key, GetLoadedTagName(Entry.Key));
				// The graph's native records are reconciled after the whole transaction. Keep its known tags
				// available while these commands replay in their original position among those records.
				TSet<FName> ReplayTags;
				for (const auto& [Old, New] : Changes->References.Published)
					if (Restored.Contains(Old)) ReplayTags.Add(bRedo ? New : Old);
				if (auto* EditorModule = FModuleManager::GetModulePtr<FSimpleQuestEditor>(TEXT("SimpleQuestEditor")))
					EditorModule->RegisterTagsForUndoRedo(ReplayTags);
				FTagRedirectConfig::RefreshSettings(Restored);
				for (auto It = Before.CreateIterator(); It; ++It)
					if (It.Value() == GetLoadedTagName(It.Key())) It.RemoveCurrent();
				if (!Before.IsEmpty()) RestoredTagLoads.Add({Changes, MoveTemp(Before)});
			}
			// Keep the allowed delayed edits in their original position among UE's native records.
			const TGuardValue<FQuestTagRedirectTransaction*> Capture(CapturingTagReferenceUndo, &Changes.Get());
			Changes->References.Restore(Restored, bRedo);
		}

		TSharedRef<FQuestTagRedirectTransaction> Changes;
	};
}

#if WITH_DEV_AUTOMATION_TESTS
TUniqueFunction<void()> QuestPublication::IsolateRedirectTransactions()
{
	return [History = MoveTemp(TagRedirectHistory), Loads = MoveTemp(RestoredTagLoads),
		Writes = MoveTemp(PendingUndoWrites)]() mutable
	{
		TagRedirectHistory = MoveTemp(History);
		RestoredTagLoads = MoveTemp(Loads);
		PendingUndoWrites = MoveTemp(Writes);
	};
}
#endif

TSharedPtr<FQuestTagRedirectTransaction> FSimpleQuestEditorUtilities::RecordTagRedirectTransaction(UObject& Owner)
{
	if (!GUndo) return nullptr;
	const auto Changes = MakeShared<FQuestTagRedirectTransaction>();
	Changes->NativeTransactionId = GUndo->GetContext().TransactionId;
	TagRedirectHistory.RemoveAll([](const auto& Change) { return !Change.IsValid(); });
	TagRedirectHistory.Add(Changes);
	GUndo->StoreUndo(&Owner, MakeUnique<FTagRedirectChange>(Changes));
	return Changes;
}

bool FSimpleQuestEditorUtilities::IsTagRedirectTransactionActive(const TSharedPtr<FQuestTagRedirectTransaction>& Transaction)
{
	return GUndo && Transaction && Transaction->NativeTransactionId.IsValid()
		&& GUndo->GetContext().TransactionId == Transaction->NativeTransactionId;
}

void FSimpleQuestEditorUtilities::PlanPendingTagRenames(const TMap<FName, FName>& Renames,
	const TSharedPtr<FQuestTagRedirectTransaction>& Transaction)
{
	if (IsTagRedirectTransactionActive(Transaction)) Transaction->References.Plan(Renames);
}

void FSimpleQuestEditorUtilities::RememberLoadedTagReferenceAsset(UObject* Asset)
{
	if (!IsInGameThread() || !Asset || !Asset->IsAsset() || CapturingDeferredTagReferences
		|| Asset->GetPackage()->HasAnyPackageFlags(PKG_ForDiffing | PKG_PlayInEditor)) return;
	const FSoftObjectPath Path(Asset);
	for (const auto& Weak : TagRedirectHistory)
	{
		const auto Transaction = Weak.Pin();
		if (!Transaction) continue;
		auto& Journal = Transaction->References;
		if (Journal.Consumers.Contains(Path)) continue;
		auto Pending = Journal.Planned;
		for (const auto& [Old, New] : Journal.Published)
			if (!Journal.Active.Contains(Old)) Pending.Add(Old, New);
		if (Pending.IsEmpty()) continue;
		const TGuardValue<bool> Planning(Journal.bPlanning, true);
		const TGuardValue<FTagReferenceJournal*> Capture(CapturingDeferredTagReferences, &Journal);
		if (auto* Blueprint = Cast<UBlueprint>(Asset)) ApplyTagRenamesToBlueprint(*Blueprint, Pending);
		else if (auto* World = Cast<UWorld>(Asset)) ApplyTagRenamesToWorld(World, Pending);
		else ApplyTagRenamesToObject(Asset, Pending);
	}
}

void FSimpleQuestEditorUtilities::PreserveTagReferenceRevision(UObject* Asset, FObjectPreSaveContext Context)
{
	if (TagRedirectHistory.IsEmpty() || !IsInGameThread() || !Asset || !Asset->IsAsset()
		|| Context.IsProceduralSave() || (Context.GetSaveFlags() & SAVE_FromAutosave) != 0 || !Context.IsUpdatingLoadedPath()) return;
	TagRedirectHistory.RemoveAll([](const auto& Change) { return !Change.IsValid(); });
	UPackage* Package = Asset->GetPackage();
	if (TagRedirectHistory.IsEmpty() || Package->ContainsMap()) return;
	const FPackagePath Source = Package->GetLoadedPath();
	if (Source.IsEmpty() || Source.GetPackageFName() != Package->GetFName()) return;
	FString TargetPackage;
	if (!FPackageName::TryConvertFilenameToLongPackageName(Context.GetTargetFilename(), TargetPackage) || TargetPackage != Package->GetName()) return;

	TArray<FAssetIdentifier> Dependencies;
	FAssetRegistryModule::GetRegistry().GetDependencies(FAssetIdentifier(Package->GetFName()), Dependencies,
		UE::AssetRegistry::EDependencyCategory::SearchableName);
	const UScriptStruct* TagType = FGameplayTag::StaticStruct();
	TSet<FName> SerializedTags;
	for (const FAssetIdentifier& Dependency : Dependencies)
	{
		if (Dependency.PackageName == TagType->GetOutermost()->GetFName() && Dependency.ObjectName == TagType->GetFName())
			SerializedTags.Add(Dependency.ValueName);
	}
	if (SerializedTags.IsEmpty()) return;

	TSharedPtr<FTagReferencePackageRevision> Preserved;
	for (const auto& WeakChange : TagRedirectHistory)
	{
		const auto Change = WeakChange.Pin();
		if (!Change || !Change->bApplied || Change->ResidentAssets.Contains(Asset)
			|| Change->RecordedReferences.Contains(GetTagAssetData(Asset))
			|| Change->PackageRevisions.Contains(Package->GetFName())) continue;
		bool bUsesRedirect = false;
		for (FName Tag : SerializedTags) bUsesRedirect |= Change->After.Contains(Tag);
		if (!bUsesRedirect) continue;
		if (!Preserved)
		{
			// Saving would commit the projected tag spelling. Keep the source revision so Undo can still distinguish
			// fields that held the old name from fields authored with the destination itself.
			IFileManager::Get().MakeDirectory(*FPaths::DiffDir(), true);
			const FString Original = Source.GetLocalFullPath();
			Preserved = MakeShared<FTagReferencePackageRevision>();
			Preserved->Filename = FPaths::CreateTempFilename(*FPaths::DiffDir(), TEXT("SimpleQuestTagUndo"), *FPaths::GetExtension(Original, true));
			if (IFileManager::Get().Copy(*Preserved->Filename, *Original) != COPY_OK)
			{
				UE_LOG(LogSimpleQuestCompiler, Warning, TEXT("Could not preserve '%s' for quest tag Undo"), *Package->GetName());
				return;
			}
		}
		Change->PackageRevisions.Add(Package->GetFName(), Preserved);
	}
}

void FSimpleQuestEditorUtilities::ConfirmTagReferenceRevisionSaved(FName PackageName)
{
	for (const auto& WeakChange : TagRedirectHistory)
	{
		if (const auto Change = WeakChange.Pin())
			if (const auto Revision = Change->PackageRevisions.FindRef(PackageName)) Revision->bSaveSucceeded = true;
	}
}

void FSimpleQuestEditorUtilities::ReconcileTagReferencesAfterUndo()
{
	ReconcileTagLoads();
}

void QuestPublication::RecordRedirectOwner(const TSharedPtr<FQuestTagRedirectTransaction>& Transaction,
	FName Source, const UQuestlineGraph& Graph, FGuid Placement)
{
	if (Transaction) Transaction->Owners.Add(Source, {FSoftObjectPath(&Graph), Placement});
}

void QuestPublication::StageUndoWrites(const UQuestlineGraph& Graph)
{
	if (PendingUndoWrites.IsEmpty()) return;
	const FSoftObjectPath Path(&Graph);
	TMap<FGuid, FName> CurrentNames;
	for (const auto& [Name, Node] : Graph.GetCompiledNodes())
	{
		if (Node) CurrentNames.Add(Node->GetQuestGuid(), Name);
	}
	for (auto& [Source, Write] : PendingUndoWrites)
	{
		if (Write.Owner.Graph != Path) continue;
		const FName* Name = CurrentNames.Find(Write.Owner.Placement);
		if (!Name) continue;
		StageUndoWrite(Graph, *Name, {Source, Write.Expected, Write.Desired}, Write.Receipt);
	}
}

void QuestPublication::ResumeUndoWrite(const FRedirectDelta& Delta, const FString& Receipt, const FSoftObjectPath& Graph, FGuid Placement)
{
	if (PendingUndoWrites.Contains(Delta.Source)) return;
	PendingUndoWrites.Add(Delta.Source, {Delta.Expected, Delta.Desired, {Graph, Placement}, Receipt});
}

bool FSimpleQuestEditorUtilities::HasPendingTagRedirectUndo()
{
	return !PendingUndoWrites.IsEmpty();
}

bool FSimpleQuestEditorUtilities::FlushPendingTagRedirectUndo()
{
	if (PendingUndoWrites.IsEmpty()) return true;
	FTagRedirectConfig Config;
	if (!Config.Read()) return false;
	TMap<FName, FName> Updates;
	TMap<FName, FName> Projection;
	for (auto It = PendingUndoWrites.CreateIterator(); It; ++It)
	{
		const FName Current = Config.Redirects.FindRef(It.Key());
		Projection.Add(It.Key(), It.Value().Desired);
		if (Current == It.Value().Desired)
		{
			It.Value().DiscardReceipt();
			It.RemoveCurrent();
		}
		else if (Current == It.Value().Expected)
		{
			Updates.Add(It.Key(), It.Value().Desired);
		}
		else
		{
			UE_LOG(LogSimpleQuestCompiler, Warning, TEXT("Cannot restore redirect '%s': it changed on disk while waiting for a write."),
				*It.Key().ToString());
			Projection.Add(It.Key(), Current);
			It.Value().DiscardReceipt();
			It.RemoveCurrent();
		}
	}
	// The saved graph already owns these edits. A locked config delays persistence, not
	// the live projection. A third-party change wins on both sides. Finish updating the
	// queue before refreshing the tag tree, which can invoke arbitrary editor listeners.
	const bool bWritten = Config.WriteDisk(Updates);
	if (bWritten)
	{
		for (const auto& Write : PendingUndoWrites) Write.Value.DiscardReceipt();
		PendingUndoWrites.Reset();
	}
	const auto& Live = GetDefault<UGameplayTagsSettings>()->GameplayTagRedirects;
	for (auto It = Projection.CreateIterator(); It; ++It)
	{
		const auto* Existing = Live.FindByPredicate([Key = It.Key()](const FGameplayTagRedirect& R) { return R.OldTagName == Key; });
		if ((Existing ? Existing->NewTagName : NAME_None) == It.Value()) It.RemoveCurrent();
	}
	FTagRedirectConfig::RefreshSettings(Projection);
	return bWritten;
}

bool FSimpleQuestEditorUtilities::FindObserverTagRenameConflict(const TMap<FName, FName>& Renames, FString& OutError)
{
	if (Renames.IsEmpty()) return false;
	const auto CheckObserver = [&Renames, &OutError](const USimpleCoreObserverComponent& Observer, const FString& PackageName)
	{
		FObservedTagRenameConflict Conflict;
		if (!Observer.FindTagRenameConflict(Renames, Conflict)) return false;
		OutError = FString::Printf(TEXT("Cannot publish this rename: %s in '%s' (%s) maps '%s' and '%s' to '%s'. Resolve the two subscriptions before compiling."),
			*Conflict.Property.ToString(), *PackageName, *Observer.GetPathName(Observer.GetPackage()),
			*Conflict.First.ToString(), *Conflict.Second.ToString(), *Conflict.Target.ToString());
		return true;
	};
	for (TObjectIterator<USimpleCoreObserverComponent> It; It; ++It)
	{
		const UPackage* Package = It->GetPackage();
		if (Package->HasAnyPackageFlags(PKG_PlayInEditor | PKG_ForDiffing)) continue;
		if (CheckObserver(**It, Package->GetName())) return true;
	}

	// A pair can collide on deserialization as well. Inspect only saved packages which reference both keys.
	TMultiMap<FName, FName> LegacyNames;
	for (const auto& Redirect : GetDefault<UGameplayTagsSettings>()->GameplayTagRedirects)
	{
		const FName Current = GetLoadedTagName(Redirect.OldTagName);
		if (!Current.IsNone() && Current != Redirect.OldTagName) LegacyNames.Add(Current, Redirect.OldTagName);
	}
	const auto ReadPackages = [&LegacyNames](FName TagName)
	{
		TArray<FName> TagSpellings{TagName};
		LegacyNames.MultiFind(TagName, TagSpellings);
		TSet<FName> Names;
		for (FName Spelling : TagSpellings)
		{
			AppendTagReferencingPackages(Spelling, Names);
		}
		return Names;
	};
	TSet<FName> Packages;
	TMap<FName, TSet<FName>> ReferencersByDestination;
	for (const auto& [Old, New] : Renames)
	{
		if (Old == New) continue;
		TSet<FName> Referencers = ReadPackages(Old);
		TSet<FName>& Previous = ReferencersByDestination.FindOrAdd(New);
		Packages.Append(Previous.Intersect(Referencers));
		Previous.Append(MoveTemp(Referencers));
	}
	for (const auto& [Destination, Referencers] : ReferencersByDestination)
	{
		const FName* MovedTo = Renames.Find(Destination);
		if (!MovedTo || *MovedTo == Destination) Packages.Append(Referencers.Intersect(ReadPackages(Destination)));
	}
	for (FName Name : Packages)
	{
		const FString SourceName = Name.ToString();
		if (const UPackage* Loaded = FindPackage(nullptr, *SourceName); Loaded && Loaded->IsFullyLoaded()) continue;
		FPackagePath RequestedPath, Source;
		if (!FPackagePath::TryFromPackageName(Name, RequestedPath) || !FPackageName::DoesPackageExist(RequestedPath, &Source)) continue;
		const FString SourceFile = Source.GetLocalFullPath();
		const FString DiffDirectory = FPaths::DiffDir();
		IFileManager& Files = IFileManager::Get();
		Files.MakeDirectory(*DiffDirectory, true);
		const FString Extension = FPaths::GetExtension(SourceFile, true);
		const FString DiffFile = FPaths::ConvertRelativePathToFull(
			FPaths::CreateTempFilename(*DiffDirectory, TEXT("SimpleQuestObserverRename_"), *Extension));
		if (Files.Copy(*DiffFile, *SourceFile, false) != COPY_OK)
		{
			OutError = FString::Printf(TEXT("Cannot check observer subscriptions in '%s' before publishing this rename: the saved package could not be copied for inspection."), *SourceName);
			return true;
		}
		ON_SCOPE_EXIT { Files.Delete(*DiffFile); };
		// Follow the editor's diff loader so a saved reference is inspected without opening its original package.
		UPackage* Inspection = DiffUtils::LoadPackageForDiff(FPackagePath::FromLocalPath(DiffFile), Source);
		if (!Inspection)
		{
			OutError = FString::Printf(TEXT("Cannot check observer subscriptions in '%s' before publishing this rename: the saved package could not be read."), *SourceName);
			return true;
		}
		bool bConflict = false;
		ForEachObjectWithOuter(Inspection, [&](UObject* Object)
		{
			if (const auto* Observer = Cast<USimpleCoreObserverComponent>(Object); Observer && !bConflict)
				bConflict = CheckObserver(*Observer, SourceName);
			Object->ClearFlags(RF_Standalone);
		});
		ResetLoaders(Inspection);
		if (bConflict) return true;
	}
	return false;
}

bool FSimpleQuestEditorUtilities::TryWriteGameplayTagRedirects(const TMap<FName, FName>& Renames, int32& OutAdded,
	const TSharedPtr<FQuestTagRedirectTransaction>& Transaction)
{
	OutAdded = 0;
	if (Renames.IsEmpty()) return true;
	bool bPublished = false;
	ON_SCOPE_EXIT
	{
		if (!bPublished) PlanPendingTagRenames(Renames, Transaction);
	};
	if (!FlushPendingTagRedirectUndo()) return false;
	FString Conflict;
	if (FindObserverTagRenameConflict(Renames, Conflict))
	{
		UE_LOG(LogSimpleQuestCompiler, Error, TEXT("%s"), *Conflict);
		return false;
	}

	FTagRedirectConfig Config;
	if (!Config.Read()) return false;
	const TMap<FName, FName>& ExistingRedirects = Config.Redirects;

	// Classify each incoming rename. Skip if OldName already maps to something - UE's resolver walks the map
	// transitively at lookup time, so a stale reference is already covered by the existing entry.
	//
	// Three collision shapes need surgery to avoid breaking adopter resolution:
	//
	// 1. Cycle closure: walking the existing redirect map from NewName eventually reaches OldName. Adding the new
	//    entry would close the chain back into a non-terminating loop.
	// 2. Cross-chain collision against existing redirects: NewName currently has an outgoing redirect that belongs
	//    to a different node's rename history. Adding the new entry would extend that other chain - adopters of the
	//    new rename's node would end up at the other chain's terminal.
	// 3. In-batch collision: OldName of this rename is also the NewName of another rename in this same compile.
	//    Neither redirect is in the existing map yet, so case 2's check against ExistingRedirects misses it. If both
	//    redirects land, adopters of the second rename's node walk transitively past the colliding name to wherever
	//    the first rename points.
	//
	// Surgery:
	//   - Cases 1 + 2: remove the existing redirect originating at NewName, knit predecessors past it, add the new
	//     entry.
	//   - Case 3: drop this rename entirely so the OTHER rename's canonical claim wins. Adopters of THIS rename's
	//     node at OldName orphan to whoever now owns the colliding name - the unavoidable cost of two nodes claiming
	//     the same name in one compile.
	//
	// Adopter references at NewName itself become ambiguous after any of these surgeries when the original chain had
	// adopters using that name - they previously walked through NewName to reach some other terminal and now resolve
	// to the new canonical instead.

	// Pre-build the set of new-names in this batch so the case-3 check is O(1) per rename.
	TSet<FName> InBatchNewNames;
	InBatchNewNames.Reserve(Renames.Num());
	for (const TPair<FName, FName>& Pair : Renames)
	{
		InBatchNewNames.Add(Pair.Value);
	}

	TSet<FName> RedirectsToRemove;
	TMap<FName, FName> RedirectsToAdd;
	for (const TPair<FName, FName>& NewPair : Renames)
	{
		const FName NewOld = NewPair.Key;
		const FName NewNew = NewPair.Value;

		if (NewOld == NewNew) continue;  // identity rename - should be pruned upstream, guard defensively

		if (const FName* Existing = ExistingRedirects.Find(NewOld))
		{
			// A failed publication may be retried after another rename. Accept an existing
			// chain only if this batch still leads to the intended canonical name.
			FName Target = *Existing;
			TSet<FName> Visited {NewOld};
			while (!Visited.Contains(Target))
			{
				Visited.Add(Target);
				const FName* Next = Renames.Find(Target);
				if (!Next) Next = ExistingRedirects.Find(Target);
				if (!Next) break;
				Target = *Next;
			}
			if (Target == NewNew && !Renames.Contains(Target) && !ExistingRedirects.Contains(Target)) continue;
			UE_LOG(LogSimpleQuestCompiler, Warning,
				TEXT("WriteGameplayTagRedirects: '%s' already redirects to '%s'; cannot publish '%s'."),
				*NewOld.ToString(), *Existing->ToString(), *NewNew.ToString());
			return false;
		}

		// Case 3: in-batch collision. OldName is also the new canonical of another rename in this compile.
		// Drop this rename so the other rename's canonical claim isn't overridden by this rename's redirect.
		if (InBatchNewNames.Contains(NewOld))
		{
			UE_LOG(LogSimpleQuestCompiler, Warning,
				TEXT("WriteGameplayTagRedirects: %s to %s - in-batch collision (%s is the new canonical of another rename in this compile); this shouldn't fire with up-front validation - please report"),
				*NewOld.ToString(), *NewNew.ToString(), *NewOld.ToString());
			continue;
		}

		// If NewName isn't currently a redirect source, this is a clean forward rename.
		const FName* NewNewSuccessorPtr = ExistingRedirects.Find(NewNew);
		if (!NewNewSuccessorPtr)
		{
			RedirectsToAdd.Add(NewOld, NewNew);
			continue;
		}
		const FName NewNewSuccessor = *NewNewSuccessorPtr;

		// NewName has an outgoing redirect. Characterize the chain (cycle vs cross-chain collision) for logging.
		FName Current = NewNew;
		int32 ChainDepth = 0;
		TSet<FName> Visited;
		bool bCycleDetected = false;
		while (true)
		{
			if (Visited.Contains(Current)) break;
			Visited.Add(Current);
			const FName* Next = ExistingRedirects.Find(Current);
			if (!Next) break;
			++ChainDepth;
			if (*Next == NewOld) { bCycleDetected = true; break; }
			Current = *Next;
		}

		// Find every existing entry pointing TO NewName - these are the predecessors we need to knit past it.
		TArray<FName> Predecessors;
		for (const TPair<FName, FName>& Entry : ExistingRedirects)
		{
			if (Entry.Value == NewNew)
			{
				Predecessors.Add(Entry.Key);
			}
		}

		// Apply the surgery.
		RedirectsToRemove.Add(NewNew);
		for (const FName& Pred : Predecessors)
		{
			RedirectsToRemove.Add(Pred);            // re-added with the new target below; net effect is a value rewrite
			RedirectsToAdd.Add(Pred, NewNewSuccessor);
		}
		RedirectsToAdd.Add(NewOld, NewNew);

		UE_LOG(LogSimpleQuestCompiler, Log,
			TEXT("WriteGameplayTagRedirects: %s to %s - %s (chain depth %d); removed %s to %s, knit %d predecessor(s) past the removed link"),
			*NewOld.ToString(),
			*NewNew.ToString(),
			bCycleDetected ? TEXT("cycle closure") : TEXT("cross-chain collision"),
			ChainDepth,
			*NewNew.ToString(),
			*NewNewSuccessor.ToString(),
			Predecessors.Num());
	}

	// When a canonical target is renamed again, keep its older aliases direct. The same command records each
	// previous destination so Undo restores the entire preceding publication, including the older aliases.
	for (const auto& Entry : ExistingRedirects)
	{
		const FName Source = Entry.Key;
		if (RedirectsToAdd.Contains(Source) || RedirectsToRemove.Contains(Source)) continue;
		FName Target = Entry.Value;
		TSet<FName> Visited{Source};
		bool bUsesNewRedirect = false;
		while (!Visited.Contains(Target))
		{
			Visited.Add(Target);
			if (const FName* Added = RedirectsToAdd.Find(Target))
			{
				Target = *Added;
				bUsesNewRedirect = true;
			}
			else if (const FName* Prior = ExistingRedirects.Find(Target); Prior && !RedirectsToRemove.Contains(Target))
			{
				Target = *Prior;
			}
			else
			{
				if (bUsesNewRedirect && Target != Entry.Value) RedirectsToAdd.Add(Source, Target);
				break;
			}
		}
	}

	TMap<FName, FName> Changes;
	for (FName Old : RedirectsToRemove) Changes.Add(Old, NAME_None);
	for (const auto& [Old, New] : RedirectsToAdd) Changes.Add(Old, New);
	for (auto It = Changes.CreateIterator(); It; ++It)
	{
		if (ExistingRedirects.FindRef(It.Key()) == It.Value()) It.RemoveCurrent();
	}
	if (!Config.WriteDisk(Changes)) return false;
	if (Transaction) RememberResidentTagConsumers(*Transaction, Changes);
	FTagRedirectConfig::RefreshSettings(Changes);

	if (Transaction)
	{
		// Bind the entire publication delta to the placement that caused it. Historical aliases
		// rewritten to the same destination need the same proof on disk after an interrupted Undo.
		TMap<FName, FRedirectOwner> Publishers;
		for (const auto& [Source, Destination] : Renames)
		{
			if (const auto* Owner = Transaction->Owners.Find(Source)) Publishers.Add(Destination, *Owner);
		}
		for (const auto& [Old, New] : Changes)
		{
			if (const auto* Owner = Publishers.Find(New)) Transaction->Owners.FindOrAdd(Old, *Owner);
			Transaction->Before.FindOrAdd(Old, ExistingRedirects.FindRef(Old));
			Transaction->After.Add(Old, New);
		}
	}
	OutAdded = RedirectsToAdd.Num();
	bPublished = true;
	return true;
}

int32 FSimpleQuestEditorUtilities::ApplyPublishedTagRenames(const TMap<FName, FName>& Renames,
	const TSharedPtr<FQuestTagRedirectTransaction>& Owner, bool bDeferred)
{
	const TGuardValue<FQuestTagRedirectTransaction*> CaptureReferences(CapturingTagReferenceUndo, Owner.Get());
	// A native transaction handles its own direct edits. Replayed writes always use the original operation.
	if (!Owner || !bDeferred) return ApplyTagRenamesToLoadedConsumers(Renames);
	return Owner->References.Publish(Renames);
}

int32 FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects(const TSet<FName>& OldTagNames)
{
	if (OldTagNames.Num() == 0) return 0;

	const FString ConfigFile = QuestPublication::ConfigDir() / TEXT("DefaultGameplayTags.ini");
	static const FString RedirectLinePrefix = TEXT("+GameplayTagRedirects=");
	static const FString OldNameMarker = TEXT("OldTagName=\"");

	FString FileContents;
	if (!FFileHelper::LoadFileToString(FileContents, *ConfigFile))
	{
		UE_LOG(LogSimpleQuestCompiler, Warning, TEXT("RemoveGameplayTagRedirects: could not read '%s'."), *ConfigFile);
		return 0;
	}

	// LINE-WISE, keeping everything that is not a targeted redirect exactly as written. Comments, blank lines, other
	// keys and other sections all survive byte-for-byte - a config file is hand-edited, and a rewrite that reformats
	// it costs the reader their own annotations.
	TArray<FString> Lines;
	FileContents.ParseIntoArrayLines(Lines, /*bCullEmpty*/ false);

	FString Rebuilt;
	int32 Removed = 0;
	for (const FString& Line : Lines)
	{
		const FString Trimmed = Line.TrimStartAndEnd();
		if (Trimmed.StartsWith(RedirectLinePrefix))
		{
			const int32 Pos = Trimmed.Find(OldNameMarker);
			if (Pos != INDEX_NONE)
			{
				const int32 Start = Pos + OldNameMarker.Len();
				const int32 End = Trimmed.Find(TEXT("\""), ESearchCase::CaseSensitive, ESearchDir::FromStart, Start);
				if (End != INDEX_NONE && OldTagNames.Contains(FName(*Trimmed.Mid(Start, End - Start))))
				{
					++Removed;
					UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("RemoveGameplayTagRedirects: dropped %s"), *Trimmed);
					continue;
				}
			}
		}
		Rebuilt += Line;
		Rebuilt += LINE_TERMINATOR;
	}

	if (Removed > 0 && !FFileHelper::SaveStringToFile(Rebuilt, *ConfigFile))
	{
		UE_LOG(LogSimpleQuestCompiler, Error, TEXT("RemoveGameplayTagRedirects: removed %d entr(ies) in memory but could "
			"not write '%s' - the file is unchanged."), Removed, *ConfigFile);
		return 0;
	}
	return Removed;
}

namespace
{
	void CollectActorBlueprintComponents(UBlueprintGeneratedClass& BlueprintClass, const AActor* DefaultActor,
		TArray<UActorComponent*>& Components)
	{
		if (DefaultActor) DefaultActor->GetComponents(Components);
		if (USimpleConstructionScript* Script = BlueprintClass.SimpleConstructionScript)
		{
			for (USCS_Node* Node : Script->GetAllNodes())
			{
				if (Node && Node->ComponentTemplate) Components.AddUnique(Node->ComponentTemplate);
			}
		}
		if (UInheritableComponentHandler* Handler = BlueprintClass.GetInheritableComponentHandler())
		{
			TArray<UActorComponent*> Templates;
			Handler->GetAllTemplates(Templates);
			for (UActorComponent* Component : Templates)
			{
				if (Component) Components.AddUnique(Component);
			}
		}
	}
}

namespace
{
	int32 ApplyTagRenamesToBlueprint(UBlueprint& Blueprint, const TMap<FName, FName>& Renames)
	{
		const UPackage* Package = Blueprint.GetPackage();
		if (Package->HasAnyPackageFlags(PKG_ForDiffing | PKG_PlayInEditor)) return 0;
		UObject* CDO = Blueprint.GeneratedClass ? Blueprint.GeneratedClass->GetDefaultObject(false) : nullptr;
		if (!CDO) return 0;

		RememberOriginalTagConsumer(Blueprint);
		int32 Swaps = FSimpleQuestEditorUtilities::ApplyTagRenamesToObject(CDO, Renames);
		if (auto* BlueprintClass = Cast<UBlueprintGeneratedClass>(Blueprint.GeneratedClass))
		{
			TArray<UActorComponent*> Components;
			CollectActorBlueprintComponents(*BlueprintClass, Cast<AActor>(CDO), Components);
			for (UActorComponent* Component : Components)
			{
				if (Component && Component->GetPackage() == Package) Swaps += ApplyTagRenamesToComponent(*Component, Renames);
			}
		}
		if (Swaps > 0) Blueprint.MarkPackageDirty();
		return Swaps;
	}
}

int32 FSimpleQuestEditorUtilities::ApplyTagRenamesToLoadedBlueprintCDOs(const TMap<FName, FName>& Renames)
{
	if (Renames.IsEmpty()) return 0;
	int32 ModifiedBPs = 0;
	for (TObjectIterator<UBlueprint> It; It; ++It)
	{
		const int32 Swaps = ApplyTagRenamesToBlueprint(**It, Renames);
		if (Swaps == 0) continue;
		++ModifiedBPs;
		UE_LOG(LogSimpleQuestCompiler, Log, TEXT("ApplyTagRenamesToLoadedBlueprintCDOs: '%s' - %d field(s) updated"),
			*It->GetName(), Swaps);
	}
	return ModifiedBPs;
}

int32 FSimpleQuestEditorUtilities::ApplyTagRenamesToLoadedAssets(const TMap<FName, FName>& Renames)
{
	if (Renames.Num() == 0) return 0;

	int32 ModifiedAssets = 0;

	for (TObjectIterator<UObject> It; It; ++It)
	{
		UObject* Asset = *It;
		if (!Asset || !Asset->IsAsset()) continue;
		if (Cast<UBlueprint>(Asset)) continue;  // covered by ApplyTagRenamesToLoadedBlueprintCDOs (CDO indirection)
		if (Cast<UWorld>(Asset)) continue;       // contents covered by ApplyTagRenamesToLoadedWorlds (per-actor walk)

		const int32 Swaps = ApplyTagRenamesToObject(Asset, Renames);
		if (Swaps > 0)
		{
			Asset->MarkPackageDirty();
			++ModifiedAssets;
			UE_LOG(LogSimpleQuestCompiler, Log, TEXT("ApplyTagRenamesToLoadedAssets: '%s' (%s) - %d field(s) updated"),
				*Asset->GetName(), *Asset->GetClass()->GetName(), Swaps);
		}
	}

	return ModifiedAssets;
}

FGameplayTag FSimpleQuestEditorUtilities::FindCompiledTagForNode(const UQuestlineNode_ContentBase* ContentNode)
{
	if (!ContentNode)
	{
		return FGameplayTag();
	}

	UEdGraph* Graph = ContentNode->GetGraph();
	if (!Graph)
	{
		return FGameplayTag();
	}

	UObject* Outer = Graph->GetOuter();
	while (UQuestlineNode_Quest* QuestNode = Cast<UQuestlineNode_Quest>(Outer))
	{
		UEdGraph* QuestGraph = QuestNode->GetGraph();
		if (!QuestGraph)
		{
			return FGameplayTag();
		}
		Outer = QuestGraph->GetOuter();
	}

	const UQuestlineGraph* QuestlineAsset = Cast<UQuestlineGraph>(Outer);
	if (!QuestlineAsset)
	{
		UE_LOG(LogSimpleQuestCompiler, Warning, TEXT("FindCompiledTagForNode: Node '%s' - Outer chain did not terminate at a UQuestlineGraph (final Outer class=%s)"),
			*ContentNode->NodeLabel.ToString(), Outer ? *Outer->GetClass()->GetName() : TEXT("null"));
		return FGameplayTag();
	}

	const auto& CompiledNodes = QuestlineAsset->GetCompiledNodes();
	for (const auto& [TagName, NodeInstance] : CompiledNodes)
	{
		if (!NodeInstance)
		{
			continue;
		}
		if (NodeInstance->GetQuestGuid() == ContentNode->QuestGuid)
		{
			return FGameplayTag::RequestGameplayTag(TagName, false);
		}
	}

	UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("FindCompiledTagForNode: Node '%s' QuestGuid=%s - no matching compiled instance"),
		*ContentNode->NodeLabel.ToString(), *ContentNode->QuestGuid.ToString());
	return FGameplayTag();
}

FGameplayTag FSimpleQuestEditorUtilities::ResolveLeafFactForOutputPin(const UEdGraphPin* OutputPin, FGameplayTag& OutSourceTag)
{
	OutSourceTag = FGameplayTag();
	if (!OutputPin) return FGameplayTag();

	UEdGraphNode* OwningNode = OutputPin->GetOwningNode();
	const UQuestlineNode_ContentBase* ContentNode = Cast<UQuestlineNode_ContentBase>(OwningNode);
	if (!ContentNode) return FGameplayTag(); // Entry/Rule nodes / combinators not covered in Session B's MVP.

	// Walk Outer chain to the containing UQuestlineGraph, then look up the source node's compiled runtime tag via
	// QuestGuid - same resolution path used by FQuestPIEDebugChannel::ResolveRuntimeTag and FindCompiledTagForNode.
	UObject* Outer = OwningNode->GetGraph() ? OwningNode->GetGraph()->GetOuter() : nullptr;
	while (Outer && !Outer->IsA<UQuestlineGraph>()) Outer = Outer->GetOuter();
	const UQuestlineGraph* QuestlineAsset = Cast<UQuestlineGraph>(Outer);
	if (!QuestlineAsset) return FGameplayTag();

	FName SourceTagName = NAME_None;
	for (const auto& [TagName, NodeInstance] : QuestlineAsset->GetCompiledNodes())
	{
		if (NodeInstance && NodeInstance->GetQuestGuid() == ContentNode->QuestGuid)
		{
			SourceTagName = TagName;
			break;
		}
	}
	if (SourceTagName.IsNone()) return FGameplayTag();

	OutSourceTag = FGameplayTag::RequestGameplayTag(SourceTagName, false);

	// Build the leaf fact per pin role - matches FQuestlineGraphCompiler::CompilePrerequisiteFromOutputPin content-node
	// branch. AnyOutcome → SimpleQuest.State.<src>.Completed (source done, regardless of path). Named path →
	// SimpleQuest.State.<src>.Path.<leaf>.
	const EQuestPinRole Role = UQuestlineNodeBase::GetPinRoleOf(OutputPin);
	if (Role == EQuestPinRole::AnyOutcomeOut)
	{
		const FName FactName = FQuestTagComposer::MakeStateFact(SourceTagName, EQuestStateLeaf::Completed);
		return FGameplayTag::RequestGameplayTag(FactName, false);
	}

	// PinName IS the path identity (FName matching the upstream K2 node's outcome tag for static placements,
	// or the sanitized PathName for dynamic placements once Bundle Y lands). No FGameplayTag round-trip needed -
	// MakeNodePathFact takes the FName directly and handles prefix stripping internally.
	const FName FactName = FQuestTagComposer::MakeNodePathFact(SourceTagName, OutputPin->PinName);
	if (FactName.IsNone()) return FGameplayTag();
	return FGameplayTag::RequestGameplayTag(FactName, false);
}

bool FSimpleQuestEditorUtilities::IsContentNodeTagCurrent(const UQuestlineNode_ContentBase* ContentNode)
{
	const FGameplayTag CompiledTag = FindCompiledTagForNode(ContentNode);
	if (!CompiledTag.IsValid())
	{
		UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("IsContentNodeTagCurrent: '%s' - FindCompiledTagForNode returned invalid (node likely not yet compiled)"),
			ContentNode ? *ContentNode->NodeLabel.ToString() : TEXT("(null)"));
		return false;
	}

	const FGameplayTag ReconstructedTag = ReconstructNodeTagInternal(ContentNode);
	if (!ReconstructedTag.IsValid())
	{
		UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("IsContentNodeTagCurrent: '%s' - Reconstructed tag invalid (label empty or Outer chain broken)"),
			*ContentNode->NodeLabel.ToString());
		return false;
	}

	const bool bMatch = (CompiledTag.GetTagName() == ReconstructedTag.GetTagName());
	return bMatch;
}

bool FSimpleQuestEditorUtilities::IsStepTagCurrent(const UQuestlineNode_Step* StepNode)
{
	return IsContentNodeTagCurrent(StepNode);
}

void FSimpleQuestEditorUtilities::SyncPinsByCategory(UEdGraphNode* Node, EEdGraphPinDirection Direction, FName PinCategory, const TArray<FName>& DesiredPinNames, const TSet<FName>& InsertBeforeCategories)
{
    if (!Node) return;

    // ----- Collect existing pins of this category (including orphaned) -----

    TArray<UEdGraphPin*> ExistingPins;
    for (UEdGraphPin* Pin : Node->Pins)
    {
        if (Pin->Direction == Direction && Pin->PinType.PinCategory == PinCategory)
        {
            ExistingPins.Add(Pin);
        }
    }

    // ----- Diff against desired set -----

    bool bChanged = false;

    TArray<UEdGraphPin*> PinsToRemove;
    for (UEdGraphPin* Pin : ExistingPins)
    {
        const bool bDesired = DesiredPinNames.Contains(Pin->PinName);
        if (bDesired && Pin->bOrphanedPin)
        {
            Pin->bOrphanedPin = false;
            bChanged = true;
        }
        else if (!bDesired && !Pin->bOrphanedPin)
        {
            if (Pin->LinkedTo.Num() > 0)
            {
                Pin->bOrphanedPin = true;
            }
            else
            {
                PinsToRemove.Add(Pin);
            }
            bChanged = true;
        }
    }

    TArray<FName> NamesToAdd;
    for (const FName& Name : DesiredPinNames)
    {
        const bool bExists = ExistingPins.ContainsByPredicate(
            [&](const UEdGraphPin* Pin) { return Pin->PinName == Name; });
        if (!bExists) NamesToAdd.Add(Name);
    }

    // ----- Apply add/remove -----

    const bool bNeedsReorder = DesiredPinNames.Num() >= 2;
    if (!bChanged && NamesToAdd.IsEmpty() && !bNeedsReorder) return;

    Node->Modify();

    for (UEdGraphPin* Pin : PinsToRemove)
    {
        Node->RemovePin(Pin);
    }

    int32 InsertIndex = INDEX_NONE;
    if (!InsertBeforeCategories.IsEmpty())
    {
        for (int32 i = 0; i < Node->Pins.Num(); i++)
        {
            if (InsertBeforeCategories.Contains(Node->Pins[i]->PinType.PinCategory))
            {
                InsertIndex = i;
                break;
            }
        }
    }

    FEdGraphPinType PinType;
    PinType.PinCategory = PinCategory;

    for (const FName& Name : NamesToAdd)
    {
        Node->CreatePin(Direction, PinType, Name, InsertIndex);
        if (InsertIndex != INDEX_NONE) ++InsertIndex;
    }

    /**
     * ----- Reorder category pins to match DesiredPinNames -----
     *
     * CreatePin appends at the end of the category range (or at InsertIndex), so a toggle-off-then-on cycle lands the new
     * pin at the bottom. Enforce the final order here by rewriting the Pins[] slots occupied by this category: desired pins
     * take the first slots in DesiredPinNames order, orphans fill the remaining slots in their original relative order.
     * Slot positions held by other categories (inputs, other output categories) are untouched.
     */
    TArray<int32> CategorySlotIndices;
    TArray<UEdGraphPin*> CategoryPins;
    for (int32 i = 0; i < Node->Pins.Num(); ++i)
    {
        UEdGraphPin* Pin = Node->Pins[i];
        if (Pin && Pin->Direction == Direction && Pin->PinType.PinCategory == PinCategory)
        {
            CategorySlotIndices.Add(i);
            CategoryPins.Add(Pin);
        }
    }

    if (CategorySlotIndices.Num() >= 2)
    {
        TMap<FName, UEdGraphPin*> ByName;
        for (UEdGraphPin* Pin : CategoryPins)
        {
            ByName.Add(Pin->PinName, Pin);
        }

        TArray<UEdGraphPin*> NewOrder;
        NewOrder.Reserve(CategoryPins.Num());

        // Desired pins in desired order
        for (const FName& Name : DesiredPinNames)
        {
            if (UEdGraphPin** Found = ByName.Find(Name))
            {
                NewOrder.Add(*Found);
                ByName.Remove(Name);
            }
        }
        // Orphans - preserve original relative order
        for (UEdGraphPin* Pin : CategoryPins)
        {
            if (ByName.Contains(Pin->PinName))
            {
                NewOrder.Add(Pin);
                ByName.Remove(Pin->PinName);
            }
        }

        for (int32 i = 0; i < CategorySlotIndices.Num() && i < NewOrder.Num(); ++i)
        {
            if (Node->Pins[CategorySlotIndices[i]] != NewOrder[i])
            {
                Node->Pins[CategorySlotIndices[i]] = NewOrder[i];
                bChanged = true;
            }
        }
    }

    if (UEdGraph* Graph = Node->GetGraph())
    {
        Graph->NotifyGraphChanged();
    }
}

void FSimpleQuestEditorUtilities::SortPinNamesAlphabetical(TArray<FName>& PinNames)
{
	PinNames.Sort([](const FName& A, const FName& B) { return A.Compare(B) < 0; });
}

void FSimpleQuestEditorUtilities::CollectActivationGroupTopology(const FGameplayTag& InGroupTag, FGroupExaminerTopology& OutTopology)
{
	OutTopology.GroupTag = InGroupTag;
	OutTopology.Setters.Empty();
	OutTopology.Getters.Empty();
	if (!InGroupTag.IsValid()) return;

	IAssetRegistry& AR = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();

	TArray<FAssetData> QuestlineAssets;
	AR.GetAssetsByClass(UQuestlineGraph::StaticClass()->GetClassPathName(), QuestlineAssets);

	const auto& TraversalPolicy = ISimpleQuestEditorModule::Get().GetTraversalPolicy();

	for (const FAssetData& AssetData : QuestlineAssets)
	{
		UQuestlineGraph* QuestlineGraph = Cast<UQuestlineGraph>(AssetData.GetAsset()); // sync load
		if (!QuestlineGraph || !QuestlineGraph->QuestlineEdGraph) continue;

		for (UEdGraphNode* Node : QuestlineGraph->QuestlineEdGraph->Nodes)
		{
			
			// Setter: backward-walk each LinkedTo of the Activate input. CollectEffectiveSources expects output-side pins
			// it can walk through (knots, utility Forward, setter Forward, getter tag dereference). Transitive group-chain
			// sources are naturally captured - a getter-dereference chain surfaces the ultimate content-node sources.
			if (UQuestlineNode_ActivationGroupEntry* Setter = Cast<UQuestlineNode_ActivationGroupEntry>(Node))
			{
				// A publisher reaches this group if it publishes on the examined tag OR on any descendant of it, because a
				// subscription receives its own channel plus everything below it. Exact equality here would hide the
				// hierarchical case entirely - the panel would report "nothing sends to this" for a channel being actively
				// sent to, and it would do so precisely on the routing behavior that makes group tags worth nesting.
				const FGameplayTag SetterTag = Setter->GetGroupTag();
				if (!SetterTag.IsValid() || !SetterTag.MatchesTag(InGroupTag)) continue;

				FGroupExaminerEndpoint Endpoint;
				Endpoint.Node = Setter;
				Endpoint.Asset = QuestlineGraph;
				Endpoint.EndpointTag = SetterTag;
				Endpoint.Match = (SetterTag == InGroupTag) ? EGroupEndpointMatch::Exact : EGroupEndpointMatch::Hierarchical;

				UEdGraphPin* ActivatePin = Setter->GetPinByRole(EQuestPinRole::ExecIn);
				if (!ActivatePin)
				{
					UE_LOG(LogSimpleQuestCompiler, Warning, TEXT("[GroupExaminer] Activation Group Entry '%s' in '%s' has no ExecIn role pin - topology will list zero sources."),
						*Setter->GetNodeTitle(ENodeTitleType::ListView).ToString(), *QuestlineGraph->GetName());
				}
				else
				{
					TSet<const UEdGraphPin*> SourcePins;
					TSet<const UEdGraphNode*> VisitedNodes;
					for (const UEdGraphPin* Linked : ActivatePin->LinkedTo)
					{
						TraversalPolicy.CollectEffectiveSources(Linked, SourcePins, VisitedNodes);
					}

					for (const UEdGraphPin* SourcePin : SourcePins)
					{
						if (!SourcePin) continue;
						FGroupExaminerReference Ref;
						Ref.Node = SourcePin->GetOwningNode();
						Ref.Asset = QuestlineGraph; // walker stays within-graph - containing asset is the current one
						Ref.PinLabel = SourcePin->PinName.ToString();
						Endpoint.References.Add(Ref);
					}
				}

				OutTopology.Setters.Add(Endpoint);
				continue;
			}


			// Getter: forward-walk from the Forward output. CollectActivationTerminals already iterates LinkedTo internally
			// and terminates at content/exit Activate or Deactivate pins, so direct invocation on the Forward pin is correct.
			if (UQuestlineNode_ActivationGroupExit* Getter = Cast<UQuestlineNode_ActivationGroupExit>(Node))
			{
				// Mirror of the setter rule, and it runs the other direction: a subscriber hears the examined tag if it
				// subscribes on that tag OR on any ANCESTOR of it, since a publish travels up to listeners above it.
				const FGameplayTag GetterTag = Getter->GetGroupTag();
				if (!GetterTag.IsValid() || !InGroupTag.MatchesTag(GetterTag)) continue;

				FGroupExaminerEndpoint Endpoint;
				Endpoint.Node = Getter;
				Endpoint.Asset = QuestlineGraph;
				Endpoint.EndpointTag = GetterTag;
				Endpoint.Match = (GetterTag == InGroupTag) ? EGroupEndpointMatch::Exact : EGroupEndpointMatch::Hierarchical;

				UEdGraphPin* ForwardPin = Getter->GetPinByRole(EQuestPinRole::ExecForwardOut);
				if (!ForwardPin)
				{
					UE_LOG(LogSimpleQuestCompiler, Warning, TEXT("[GroupExaminer] Activation Group Exit '%s' in '%s' has no ExecForwardOut role pin - topology will list zero sources."),
						*Getter->GetNodeTitle(ENodeTitleType::ListView).ToString(), *QuestlineGraph->GetName());
				}
				else
				{
					TSet<const UEdGraphPin*> Terminals;
					TSet<const UEdGraphNode*> VisitedNodes;
					TraversalPolicy.CollectActivationTerminals(ForwardPin, Terminals, VisitedNodes);

					for (const UEdGraphPin* Terminal : Terminals)
					{
						if (!Terminal) continue;
						FGroupExaminerReference Ref;
						Ref.Node = Terminal->GetOwningNode();
						Ref.Asset = QuestlineGraph;
						Ref.PinLabel = Terminal->PinName.ToString();
						Endpoint.References.Add(Ref);
					}
				}

				OutTopology.Getters.Add(Endpoint);
				continue;
			}
		}
	}
}

namespace PrereqExaminer_Internal
{
	/**
	 * Finds the Prerequisite Rule Entry whose GroupTag matches RuleTag, searching Graph and the inner graph of every
	 * Quest container within it, or nullptr.
	 *
	 * The descent is the point rather than a nicety: a rule's whole purpose is to be written in one place and read in
	 * another, and a Quest container is one of the boundaries it is meant to cross. Searching only the flat node list
	 * meant a rule written inside one container and read inside a sibling resolved to nothing, and the Examiner
	 * reported "(rule has no Enter expression wired)" on a rule that was wired perfectly well.
	 */
	UQuestlineNode_PrerequisiteRuleEntry* FindRuleEntryInGraph(const UEdGraph* Graph, const FGameplayTag& RuleTag)
	{
		if (!Graph || !RuleTag.IsValid()) return nullptr;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (UQuestlineNode_PrerequisiteRuleEntry* Entry = Cast<UQuestlineNode_PrerequisiteRuleEntry>(Node))
			{
				if (Entry->GroupTag == RuleTag) return Entry;
			}
		}

		// Containers second, so a match in the graph the caller handed us still wins - keeps the common case cheap and
		// makes the result independent of container ordering.
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (const UQuestlineNode_Quest* QuestNode = Cast<UQuestlineNode_Quest>(Node))
			{
				if (UQuestlineNode_PrerequisiteRuleEntry* Found = FindRuleEntryInGraph(QuestNode->GetInnerGraph(), RuleTag))
				{
					return Found;
				}
			}
		}
		return nullptr;
	}

    /**
     * Project-wide lookup for the Rule Entry defining a given tag. Local graph first (common case); AR scan + sync-load
     * fallback for cross-asset references. Relies on the compile-time duplicate-tag detection pass to guarantee one
     * authoritative Entry per tag at compile; if two exist at authoring time this returns the first match.
     */
    UQuestlineNode_PrerequisiteRuleEntry* ResolveRuleEntry(const UEdGraph* LocalGraph, const FGameplayTag& RuleTag)
    {
        if (!RuleTag.IsValid()) return nullptr;

		// Local graph first, then the whole asset the caller's graph belongs to. A rule read inside one Quest container
		// is commonly written inside a sibling, which is neither the local graph nor another asset - without the second
		// search that case fell through to the registry scan, or missed entirely when the Entry sat in a container.
		if (UQuestlineNode_PrerequisiteRuleEntry* Local = FindRuleEntryInGraph(LocalGraph, RuleTag)) return Local;

		if (const UQuestlineGraph* OwningAsset = LocalGraph ? LocalGraph->GetTypedOuter<UQuestlineGraph>() : nullptr)
		{
			if (UQuestlineNode_PrerequisiteRuleEntry* InAsset = FindRuleEntryInGraph(OwningAsset->QuestlineEdGraph, RuleTag))
			{
				return InAsset;
			}
		}

        const FAssetRegistryModule& AR = FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry");
        TArray<FAssetData> Assets;
        AR.Get().GetAssetsByClass(UQuestlineGraph::StaticClass()->GetClassPathName(), Assets);
        for (const FAssetData& Data : Assets)
        {
            UQuestlineGraph* Loaded = Cast<UQuestlineGraph>(Data.GetAsset());
            if (!Loaded || Loaded->QuestlineEdGraph == LocalGraph) continue;
            if (UQuestlineNode_PrerequisiteRuleEntry* Found = FindRuleEntryInGraph(Loaded->QuestlineEdGraph, RuleTag))
            {
                return Found;
            }
        }
        return nullptr;
    }

    /** Forward declaration - recursion inside the namespace. */
    int32 WalkFromOutputPin(const UEdGraphPin* OutputPin, FPrereqExaminerTree& Tree, TSet<const UEdGraphNode*>& RuleEntriesVisited);

    /** Adds a combinator node (And/Or/Not) and recursively walks its PrereqIn pins into ChildIndices. */
    int32 EmitCombinator(UEdGraphNode* CombinatorNode, EPrereqExaminerNodeType Type, const FText& Label,
        FPrereqExaminerTree& Tree, TSet<const UEdGraphNode*>& RuleEntriesVisited)
    {
        FPrereqExaminerNode NewNode;
        NewNode.Type = Type;
        NewNode.DisplayLabel = Label;
        NewNode.SourceNode = CombinatorNode;
        const int32 Index = Tree.Nodes.Add(NewNode);

        if (const UQuestlineNodeBase* Base = Cast<UQuestlineNodeBase>(CombinatorNode))
        {
            TArray<UEdGraphPin*> Inputs;
            Base->GetPinsByRole(EQuestPinRole::PrereqIn, Inputs);
            for (UEdGraphPin* InPin : Inputs)
            {
                if (!InPin || InPin->LinkedTo.Num() == 0) continue;
                const int32 ChildIdx = WalkFromOutputPin(InPin->LinkedTo[0], Tree, RuleEntriesVisited);
                if (ChildIdx != INDEX_NONE) Tree.Nodes[Index].ChildIndices.Add(ChildIdx);
            }
        }
        return Index;
    }

    int32 WalkFromOutputPin(const UEdGraphPin* OutputPin, FPrereqExaminerTree& Tree, TSet<const UEdGraphNode*>& RuleEntriesVisited)
    {
        if (!OutputPin) return INDEX_NONE;
        UEdGraphNode* OwningNode = OutputPin->GetOwningNode();
        if (!OwningNode) return INDEX_NONE;

        // Knots: transparent passthrough - walk through KnotIn's upstream.
        if (UQuestlineNode_Knot* Knot = Cast<UQuestlineNode_Knot>(OwningNode))
        {
            if (UEdGraphPin* KnotIn = Knot->FindPin(TEXT("KnotIn"), EGPD_Input))
            {
                if (KnotIn->LinkedTo.Num() > 0) return WalkFromOutputPin(KnotIn->LinkedTo[0], Tree, RuleEntriesVisited);
            }
            return INDEX_NONE;
        }

        // Combinators.
        if (Cast<UQuestlineNode_PrerequisiteAnd>(OwningNode))
        {
            return EmitCombinator(OwningNode, EPrereqExaminerNodeType::And,
                NSLOCTEXT("SimpleQuestEditor", "PrereqExaminerAnd", "AND"), Tree, RuleEntriesVisited);
        }
        if (Cast<UQuestlineNode_PrerequisiteOr>(OwningNode))
        {
            return EmitCombinator(OwningNode, EPrereqExaminerNodeType::Or,
                NSLOCTEXT("SimpleQuestEditor", "PrereqExaminerOr", "OR"), Tree, RuleEntriesVisited);
        }
        if (Cast<UQuestlineNode_PrerequisiteNot>(OwningNode))
        {
            return EmitCombinator(OwningNode, EPrereqExaminerNodeType::Not,
                NSLOCTEXT("SimpleQuestEditor", "PrereqExaminerNot", "NOT"), Tree, RuleEntriesVisited);
        }

        // Rule Entry Forward: direct-eval - inline the Entry's Enter expression (no RuleRef emitted).
        if (UQuestlineNode_PrerequisiteRuleEntry* Entry = Cast<UQuestlineNode_PrerequisiteRuleEntry>(OwningNode))
        {
            if (UEdGraphPin* EnterPin = Entry->GetPinByRole(EQuestPinRole::PrereqIn))
            {
                if (EnterPin->LinkedTo.Num() > 0) return WalkFromOutputPin(EnterPin->LinkedTo[0], Tree, RuleEntriesVisited);
            }
            return INDEX_NONE;
        }

        // Rule Exit: emit a RuleRef, drill into the defining Entry's Enter expression.
        if (UQuestlineNode_PrerequisiteRuleExit* Exit = Cast<UQuestlineNode_PrerequisiteRuleExit>(OwningNode))
        {
            FPrereqExaminerNode Ref;
            Ref.Type = EPrereqExaminerNodeType::RuleRef;
            Ref.LeafTag = Exit->GroupTag;
            Ref.SourceNode = Exit;
            const FString RuleName = Exit->GroupTag.IsValid() ? Exit->GroupTag.GetTagName().ToString() : TEXT("(unset)");
            Ref.DisplayLabel = FText::FromString(FString::Printf(TEXT("Rule: %s"), *RuleName));

            UQuestlineNode_PrerequisiteRuleEntry* DefiningEntry =
                ResolveRuleEntry(OwningNode->GetGraph(), Exit->GroupTag);
            Ref.RuleEntryNode = DefiningEntry;

            const int32 Index = Tree.Nodes.Add(Ref);

        	// Cycle-guarded eager drill-down into the rule's Enter expression.
        	if (DefiningEntry && !RuleEntriesVisited.Contains(DefiningEntry))
        	{
        		RuleEntriesVisited.Add(DefiningEntry);
        		if (UEdGraphPin* EnterPin = DefiningEntry->GetPinByRole(EQuestPinRole::PrereqIn))
        		{
        			if (EnterPin->LinkedTo.Num() > 0)
        			{
        				// Everything this sub-walk appends belongs to the RULE's compiled expression, so it has to be
        				// evaluated against the rule's instance rather than against the pinned node. Stamp the range
        				// the walk added, skipping anything already stamped - a nested rule's own drill ran first and
        				// its nodes belong to the deeper entry, not this one.
        				const int32 FirstAdded = Tree.Nodes.Num();
        				const int32 ChildIdx = WalkFromOutputPin(EnterPin->LinkedTo[0], Tree, RuleEntriesVisited);
        				for (int32 i = FirstAdded; i < Tree.Nodes.Num(); ++i)
        				{
        					if (!Tree.Nodes[i].EvaluationOwner.IsValid())
        					{
        						Tree.Nodes[i].EvaluationOwner = DefiningEntry;
        					}
        				}
        				if (ChildIdx != INDEX_NONE) Tree.Nodes[Index].ChildIndices.Add(ChildIdx);
        			}
        		}
        	}
            return Index;
        }

    	// Getter-shaped leaves read a fact or the resolution registry directly and have no source content node, so
        // the channel correlates them by the tag alone. They must be recognized ahead of the content-node branch below,
        // which would otherwise file them under their pin name ("Exit") with no tag for the channel to find.
        if (const UQuestlineNode_PrerequisiteFactTag* FactNode = Cast<UQuestlineNode_PrerequisiteFactTag>(OwningNode))
        {
            FPrereqExaminerNode Leaf;
            Leaf.Type = EPrereqExaminerNodeType::Leaf;
            Leaf.SourceNode = OwningNode;
            Leaf.LeafTag = FactNode->GetGroupTag();
            Leaf.LeafSourceLabel = OwningNode->GetNodeTitle(ENodeTitleType::ListView);
            Leaf.LeafPathHeader = NSLOCTEXT("SimpleQuestEditor", "PrereqExaminerFactHeader", "Fact: ");
            Leaf.LeafPathLabel = Leaf.LeafTag.IsValid() ? FText::FromName(Leaf.LeafTag.GetTagName())
                                                        : NSLOCTEXT("SimpleQuestEditor", "PrereqExaminerNoTag", "(no tag set)");
            Leaf.DisplayLabel = FText::Format(NSLOCTEXT("SimpleQuestEditor", "PrereqExaminerFactLabel", "Fact: {0}"), Leaf.LeafPathLabel);
            return Tree.Nodes.Add(Leaf);
        }
        if (const UQuestlineNode_PrerequisiteOutcome* OutcomeNode = Cast<UQuestlineNode_PrerequisiteOutcome>(OwningNode))
        {
            FPrereqExaminerNode Leaf;
            Leaf.Type = EPrereqExaminerNodeType::Leaf;
            Leaf.SourceNode = OwningNode;
            Leaf.LeafTag = OutcomeNode->GetGroupTag();
            Leaf.LeafSourceLabel = OwningNode->GetNodeTitle(ENodeTitleType::ListView);
            FString Remainder = Leaf.LeafTag.IsValid() ? Leaf.LeafTag.ToString() : TEXT("(no tag set)");
            FQuestTagComposer::TryStripOutcomePrefix(Remainder);
            Leaf.LeafPathLabel = FText::FromString(Remainder);
            Leaf.DisplayLabel = FText::Format(NSLOCTEXT("SimpleQuestEditor", "PrereqExaminerOutcomeLabel", "Outcome: {0}"), Leaf.LeafPathLabel);
            return Tree.Nodes.Add(Leaf);
        }

    	// Everything else (content nodes, Start terminal, etc.) compiles to a Leaf under the compiler's semantics.
    	FPrereqExaminerNode Leaf;
    	Leaf.Type = EPrereqExaminerNodeType::Leaf;
    	Leaf.SourceNode = OwningNode;

    	// Populate the compiler-equivalent fact tag and source runtime tag so the panel can query PIE state per leaf.
    	// Both stay invalid for node types the helper doesn't cover (Entry outcome leaves, etc.) - the panel then
    	// renders neutral for those leaves rather than a misleading "NotStarted" grey.
    	Leaf.LeafTag = FSimpleQuestEditorUtilities::ResolveLeafFactForOutputPin(OutputPin, Leaf.LeafSourceTag);

    	// Split source + outcome labels so the leaf widget can render each on its own row with a bold header.
    	Leaf.LeafSourceLabel = FText::FromString(OwningNode->GetNodeTitle(ENodeTitleType::ListView).ToString());
    	const EQuestPinRole Role = UQuestlineNodeBase::GetPinRoleOf(OutputPin);
    	if (Role == EQuestPinRole::AnyOutcomeOut)
    	{
    		Leaf.bLeafIsAnyOutcome = true;
    		Leaf.LeafPathLabel = FText::FromString(TEXT("Any Outcome"));
    	}
    	else
    	{
    		Leaf.LeafPathIdentity = OutputPin->PinName;
    		// Tag-picker syntax: strip the SimpleQuest.Outcome. root (present on static outcome-derived pin
    		// names), then split the remainder into category prefix and leaf so the widget can render the hierarchy
    		// de-emphasized above the leaf. Bare path identities (dynamic placements) lack the prefix and the dot -
    		// they fall through to the no-LastDot branch with the whole identity going to LeafPathLabel.
    		FString Remainder = OutputPin->PinName.ToString();
    		FQuestTagComposer::TryStripOutcomePrefix(Remainder);

    		int32 LastDot = INDEX_NONE;
    		if (Remainder.FindLastChar(TEXT('.'), LastDot))
    		{
    			Leaf.LeafPathCategory = FText::FromString(Remainder.Left(LastDot + 1)); // includes trailing dot
    			Leaf.LeafPathLabel    = FText::FromString(Remainder.Mid(LastDot + 1));
    		}
    		else
    		{
    			Leaf.LeafPathLabel = FText::FromString(Remainder);
    		}
    	}

    	// DisplayLabel retained for any legacy consumers (currently none for Leaf - pills filter by type - but kept
    	// populated for diagnostics / future reuse).
    	Leaf.DisplayLabel = FText::FromString(FString::Printf(TEXT("%s: %s%s"), *Leaf.LeafSourceLabel.ToString(), *Leaf.LeafPathCategory.ToString(), *Leaf.LeafPathLabel.ToString()));

    	return Tree.Nodes.Add(Leaf);
    }

	/**
     * The node whose compiled expression contains the expression under `Node`: the content node or Prerequisite Gate the
     * prerequisite wire eventually feeds, found by walking forward through knots, combinators, and - for a rule - from
     * the Rule Entry to its Exits in the same graph. Null when nothing in this graph consumes it. Visited guards the
     * walk against a wiring cycle.
     */
    UEdGraphNode* FindPrereqConsumer(UEdGraphNode* Node, TSet<const UEdGraphNode*>& Visited)
    {
        if (!Node || Visited.Contains(Node)) return nullptr;
        Visited.Add(Node);

        TArray<UEdGraphPin*> Outputs;
        if (const UQuestlineNode_Knot* Knot = Cast<UQuestlineNode_Knot>(Node))
        {
            if (UEdGraphPin* KnotOut = Knot->FindPin(TEXT("KnotOut"), EGPD_Output)) Outputs.Add(KnotOut);
        }
        else if (const UQuestlineNode_PrerequisiteRuleEntry* Entry = Cast<UQuestlineNode_PrerequisiteRuleEntry>(Node))
        {
            // A rule is consumed through its Exits. Only this graph's are reachable from here; a rule consumed
            // elsewhere evaluates when that consumer is pinned instead.
            if (UEdGraph* Graph = Node->GetGraph())
            {
                for (UEdGraphNode* Candidate : Graph->Nodes)
                {
                    const UQuestlineNode_PrerequisiteRuleExit* Exit = Cast<UQuestlineNode_PrerequisiteRuleExit>(Candidate);
                    if (!Exit || Exit->GetGroupTag() != Entry->GetGroupTag()) continue;
                    if (UEdGraphNode* Consumer = FindPrereqConsumer(Candidate, Visited)) return Consumer;
                }
            }
            return nullptr;
        }
        else if (const UQuestlineNodeBase* Base = Cast<UQuestlineNodeBase>(Node))
        {
            Base->GetPinsByRole(EQuestPinRole::PrereqOut, Outputs);
        }

        for (UEdGraphPin* Out : Outputs)
        {
            if (!Out) continue;
            for (UEdGraphPin* Linked : Out->LinkedTo)
            {
                UEdGraphNode* Downstream = Linked ? Linked->GetOwningNode() : nullptr;
                if (!Downstream) continue;

                const bool bPassThrough = Cast<UQuestlineNode_Knot>(Downstream)
                    || Cast<UQuestlineNode_PrerequisiteBase>(Downstream)
                    || Cast<UQuestlineNode_PrerequisiteRuleEntry>(Downstream);
                if (!bPassThrough) return Downstream;   // a content node or a utility node with a Prerequisites pin

                if (UEdGraphNode* Consumer = FindPrereqConsumer(Downstream, Visited)) return Consumer;
            }
        }
        return nullptr;
    }
}

FPrereqExaminerTree FSimpleQuestEditorUtilities::CollectPrereqExpressionTopology(UEdGraphNode* ContextNode)
{
	
    FPrereqExaminerTree Tree;
    Tree.ContextNode = ContextNode;
    if (!ContextNode) return Tree;

    using namespace PrereqExaminer_Internal;
    TSet<const UEdGraphNode*> RuleEntriesVisited;

	// Rule Entry: header populated; walk its own Enter expression.
	if (UQuestlineNode_PrerequisiteRuleEntry* Entry = Cast<UQuestlineNode_PrerequisiteRuleEntry>(ContextNode))
	{
		Tree.RuleTag = Entry->GroupTag;
		Tree.RuleEntryNode = Entry;
		RuleEntriesVisited.Add(Entry);

		UEdGraphPin* EnterPin = Entry->GetPinByRole(EQuestPinRole::PrereqIn);
		if (EnterPin && EnterPin->LinkedTo.Num() > 0)
		{
			Tree.RootIndex = WalkFromOutputPin(EnterPin->LinkedTo[0], Tree, RuleEntriesVisited);
		}
		TSet<const UEdGraphNode*> Visited;
		Tree.EvaluationNode = FindPrereqConsumer(ContextNode, Visited);
		return Tree;
	}

    // Rule Exit: header populated; resolve to the defining Entry, walk ITS Enter expression.
    if (UQuestlineNode_PrerequisiteRuleExit* Exit = Cast<UQuestlineNode_PrerequisiteRuleExit>(ContextNode))
    {
        Tree.RuleTag = Exit->GroupTag;
        if (UQuestlineNode_PrerequisiteRuleEntry* Defining = ResolveRuleEntry(ContextNode->GetGraph(), Exit->GroupTag))
        {
            Tree.RuleEntryNode = Defining;
            RuleEntriesVisited.Add(Defining);
            if (UEdGraphPin* EnterPin = Defining->GetPinByRole(EQuestPinRole::PrereqIn))
            {
                if (EnterPin->LinkedTo.Num() > 0)
                    Tree.RootIndex = WalkFromOutputPin(EnterPin->LinkedTo[0], Tree, RuleEntriesVisited);
            }
        }
    	TSet<const UEdGraphNode*> Visited;
    	Tree.EvaluationNode = FindPrereqConsumer(ContextNode, Visited);
        return Tree;
    }

    // Combinator context: emit the combinator itself as root, walking its inputs.
    if (Cast<UQuestlineNode_PrerequisiteAnd>(ContextNode))
    {
        Tree.RootIndex = EmitCombinator(ContextNode, EPrereqExaminerNodeType::And,
            NSLOCTEXT("SimpleQuestEditor", "PrereqExaminerAnd", "AND"), Tree, RuleEntriesVisited);
    	TSet<const UEdGraphNode*> Visited;
    	Tree.EvaluationNode = FindPrereqConsumer(ContextNode, Visited);
        return Tree;
    }
    if (Cast<UQuestlineNode_PrerequisiteOr>(ContextNode))
    {
        Tree.RootIndex = EmitCombinator(ContextNode, EPrereqExaminerNodeType::Or,
            NSLOCTEXT("SimpleQuestEditor", "PrereqExaminerOr", "OR"), Tree, RuleEntriesVisited);
    	TSet<const UEdGraphNode*> Visited;
    	Tree.EvaluationNode = FindPrereqConsumer(ContextNode, Visited);
        return Tree;
    }
    if (Cast<UQuestlineNode_PrerequisiteNot>(ContextNode))
    {
        Tree.RootIndex = EmitCombinator(ContextNode, EPrereqExaminerNodeType::Not,
            NSLOCTEXT("SimpleQuestEditor", "PrereqExaminerNot", "NOT"), Tree, RuleEntriesVisited);
    	TSet<const UEdGraphNode*> Visited;
    	Tree.EvaluationNode = FindPrereqConsumer(ContextNode, Visited);
        return Tree;
    }
	
	// A Fact Tag or Outcome node as the context IS the expression: emit it as the root leaf by walking from its own
	// output, exactly as a consumer's walk would, and evaluate it against the consumer it feeds.
	if (Cast<UQuestlineNode_PrerequisiteFactTag>(ContextNode) || Cast<UQuestlineNode_PrerequisiteOutcome>(ContextNode))
	{
		if (UEdGraphPin* OutPin = Cast<UQuestlineNodeBase>(ContextNode)->GetPinByRole(EQuestPinRole::PrereqOut))
		{
			Tree.RootIndex = WalkFromOutputPin(OutPin, Tree, RuleEntriesVisited);
		}
		{ TSet<const UEdGraphNode*> Visited; Tree.EvaluationNode = FindPrereqConsumer(ContextNode, Visited); }
		return Tree;
	}

	// Content node or Prerequisite Gate context: walk the Prerequisites input. This node owns the compiled expression.
	if (UQuestlineNodeBase* Base = Cast<UQuestlineNodeBase>(ContextNode))
	{
		Tree.EvaluationNode = ContextNode;
		if (UEdGraphPin* PrereqPin = Base->GetPinByRole(EQuestPinRole::PrereqIn))
		{
			if (PrereqPin->LinkedTo.Num() > 0) Tree.RootIndex = WalkFromOutputPin(PrereqPin->LinkedTo[0], Tree, RuleEntriesVisited);
		}
	}
	return Tree;
}

void FSimpleQuestEditorUtilities::AddExaminePrereqExpressionEntry(FToolMenuSection& Section, UEdGraphNode* ContextNode)
{
    Section.AddMenuEntry(
        TEXT("ExaminePrereqExpression"),
        NSLOCTEXT("SimpleQuestEditor", "ExaminePrereqExpression_Label", "Examine Prerequisite Expression"),
        NSLOCTEXT("SimpleQuestEditor", "ExaminePrereqExpression_Tooltip",
            "Pin this node's prerequisite expression to the Prerequisite Examiner panel for real-time inspection as you edit."),
        FSlateIcon(),
        FUIAction(FExecuteAction::CreateLambda([ContextNode]()
        {
            if (FQuestlineGraphEditor* Editor = GetEditorForNode(ContextNode))
            {
                Editor->PinPrereqExaminer(ContextNode);
            }
        }))
    );
}

void FSimpleQuestEditorUtilities::NavigateToEdGraphNode(const UEdGraphNode* Node)
{
	if (!Node || !Node->GetGraph() || !GEditor) return;

	UQuestlineGraph* QuestlineGraph = nullptr;
	for (UObject* Outer = Node->GetGraph(); Outer; Outer = Outer->GetOuter())
	{
		QuestlineGraph = Cast<UQuestlineGraph>(Outer);
		if (QuestlineGraph) break;
	}
	if (!QuestlineGraph) return;

	UAssetEditorSubsystem* EditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	EditorSubsystem->OpenEditorForAsset(QuestlineGraph);

	if (IAssetEditorInstance* EditorInstance = EditorSubsystem->FindEditorForAsset(QuestlineGraph, false))
	{
		static_cast<FQuestlineGraphEditor*>(EditorInstance)->NavigateToLocation(Node->GetGraph(), const_cast<UEdGraphNode*>(Node));
	}
}

FQuestlineGraphEditor* FSimpleQuestEditorUtilities::GetEditorForGraph(const UEdGraph* Graph)
{
	// An inner Quest graph's outer chain runs up through its Quest node to the asset, so this finds the asset from any depth
	UQuestlineGraph* QuestlineGraph = Graph ? Graph->GetTypedOuter<UQuestlineGraph>() : nullptr;
	if (!QuestlineGraph || !GEditor) return nullptr;

	UAssetEditorSubsystem* EditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	if (!EditorSubsystem) return nullptr;

	IAssetEditorInstance* EditorInstance = EditorSubsystem->FindEditorForAsset(QuestlineGraph, /*bFocusIfOpen=*/ false);
	if (!EditorInstance) return nullptr;

	return static_cast<FQuestlineGraphEditor*>(EditorInstance);
}

FQuestlineGraphEditor* FSimpleQuestEditorUtilities::GetEditorForNode(const UEdGraphNode* Node)
{
	return Node ? GetEditorForGraph(Node->GetGraph()) : nullptr;
}

TSharedPtr<SGraphEditor> FSimpleQuestEditorUtilities::GetGraphEditorShowing(const UEdGraph* Graph)
{
	FQuestlineGraphEditor* Editor = GetEditorForGraph(Graph);
	if (!Editor) return nullptr;

	TSharedPtr<SGraphEditor> GraphEd = Editor->GetCurrentGraphEditor();
	if (!GraphEd.IsValid() || GraphEd->GetCurrentGraph() != Graph) return nullptr;
	return GraphEd;
}

void FSimpleQuestEditorUtilities::AddExamineGroupConnectionsEntry(FToolMenuSection& Section, UEdGraphNode* Node, FGameplayTag GroupTag)
{
	Section.AddMenuEntry(
		TEXT("ExamineGroupConnections"),
		NSLOCTEXT("SimpleQuestEditor", "ExamineGroupConnections_Label", "Examine Group Connections"),
		NSLOCTEXT("SimpleQuestEditor", "ExamineGroupConnections_Tooltip",
			"Open the Group Examiner panel and pin this group - shows all setters, getters, and their connections across the project. Disabled when this node has no group tag set."),
		FSlateIcon(),
		FUIAction(
			FExecuteAction::CreateLambda([WeakNode = TWeakObjectPtr<UEdGraphNode>(Node), GroupTag]()
			{
				UEdGraphNode* PinnedNode = WeakNode.Get();
				if (!PinnedNode) return;
				if (FQuestlineGraphEditor* Editor = FSimpleQuestEditorUtilities::GetEditorForNode(PinnedNode))
				{
					Editor->PinGroupExaminer(GroupTag, PinnedNode);
				}
			}),
			FCanExecuteAction::CreateLambda([GroupTag]()
			{
				return GroupTag.IsValid();
			})
		)
	);
}

namespace
{
	/** Builds the project-wide compiled-tag universe via Asset Registry scan - no sync-load. */
	TSet<FName> BuildCompiledTagUniverse()
	{
		TSet<FName> Universe;

		IAssetRegistry& AR = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		TArray<FAssetData> QuestlineAssets;
		AR.GetAssetsByClass(UQuestlineGraph::StaticClass()->GetClassPathName(), QuestlineAssets);

		for (const FAssetData& AssetData : QuestlineAssets)
		{
			const FString CompiledTagsJoined = AssetData.GetTagValueRef<FString>(TEXT("CompiledQuestTags"));
			if (CompiledTagsJoined.IsEmpty()) continue;

			TArray<FString> TagStrs;
			CompiledTagsJoined.ParseIntoArray(TagStrs, TEXT("|"));
			for (const FString& TagStr : TagStrs) Universe.Add(FName(*TagStr));
		}
		return Universe;
	}

	/** Creates a tokenized diagnostic with a clickable node-navigation action token appended. */
	TSharedRef<FTokenizedMessage> BuildValidationMessage(EMessageSeverity::Type Severity, const FText& LeadingText, const UEdGraphNode* TargetNode)
	{
		TSharedRef<FTokenizedMessage> Msg = FTokenizedMessage::Create(Severity);
		Msg->AddToken(FTextToken::Create(LeadingText));

		if (TargetNode)
		{
			TWeakObjectPtr<const UEdGraphNode> WeakNode = TargetNode;
			Msg->AddToken(FActionToken::Create(
				FText::FromString(TargetNode->GetNodeTitle(ENodeTitleType::ListView).ToString()),
				NSLOCTEXT("SimpleQuestEditor", "ValidateNavigateTooltip", "Navigate to this node in the graph editor"),
				FOnActionTokenExecuted::CreateLambda([WeakNode]()
				{
					if (const UEdGraphNode* Node = WeakNode.Get())
					{
						FSimpleQuestEditorUtilities::NavigateToEdGraphNode(Node);
					}
				})));
		}
		return Msg;
	}

	/** Recursively collects every UEdGraphNode reachable from this graph - through Quest inner graphs, etc. */
	void CollectAllNodesRecursive(const UEdGraph* Graph, TArray<UEdGraphNode*>& OutNodes)
	{
		if (!Graph) return;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (!Node) continue;
			OutNodes.Add(Node);
			if (const UQuestlineNode_Quest* QuestNode = Cast<UQuestlineNode_Quest>(Node))
			{
				CollectAllNodesRecursive(QuestNode->GetInnerGraph(), OutNodes);
			}
		}
	}
}

FSimpleQuestEditorUtilities::FQuestTagValidationResult FSimpleQuestEditorUtilities::ValidateProjectPrereqTags()
{
	FQuestTagValidationResult Result;

	// Collected project-wide so we can cross-reference Rule Entries vs Rule Exits after the main walk.
	// Values: the emitting node, for FActionToken navigation on the unused-entry warning.
	TMap<FName, TWeakObjectPtr<const UEdGraphNode>> RuleEntryTags;
	TMap<FName, TArray<TWeakObjectPtr<const UEdGraphNode>>> RuleExitsByTag;

	IAssetRegistry& AR = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	TArray<FAssetData> QuestlineAssets;
	AR.GetAssetsByClass(UQuestlineGraph::StaticClass()->GetClassPathName(), QuestlineAssets);

	for (const FAssetData& AssetData : QuestlineAssets)
	{
		UQuestlineGraph* Asset = Cast<UQuestlineGraph>(AssetData.GetAsset());
		if (!Asset || !Asset->QuestlineEdGraph) continue;

		TArray<UEdGraphNode*> AllNodes;
		CollectAllNodesRecursive(Asset->QuestlineEdGraph, AllNodes);

		for (UEdGraphNode* Node : AllNodes)
		{
			// Rule Entry: stash the GroupTag + weak node ref; cross-referenced post-scan.
			if (UQuestlineNode_PrerequisiteRuleEntry* RuleEntry = Cast<UQuestlineNode_PrerequisiteRuleEntry>(Node))
			{
				const FGameplayTag GroupTag = RuleEntry->GetGroupTag();
				if (GroupTag.IsValid())
				{
					RuleEntryTags.Add(GroupTag.GetTagName(), RuleEntry);
				}
				continue;
			}

			// Rule Exit: stash per-tag + unset-tag guard. Entry/Exit cross-reference happens post-walk so we catch stale-registered
			// tags too (the case where the Entry was deleted but its GroupTag lingers in the runtime tag manager).
			if (UQuestlineNode_PrerequisiteRuleExit* RuleExit = Cast<UQuestlineNode_PrerequisiteRuleExit>(Node))
			{
				const FGameplayTag GroupTag = RuleExit->GetGroupTag();
				if (GroupTag.IsValid())
				{
					RuleExitsByTag.FindOrAdd(GroupTag.GetTagName()).Add(RuleExit);
				}
				else
				{
					const FText Lead = FText::Format(
						NSLOCTEXT("SimpleQuestEditor", "ValidateRuleExitUnsetLead",
							"[{0}] Rule Exit has no GroupTag set:"),
						FText::FromString(Asset->GetName()));
					Result.Diagnostics.Emplace(BuildValidationMessage(EMessageSeverity::Error, Lead, RuleExit), EMessageSeverity::Error);
					++Result.ErrorCount;
				}
				continue;
			}

			// Content node: walk the prereq expression tree and check each leaf's fact tag against the runtime tag manager.
			UQuestlineNode_ContentBase* ContentNode = Cast<UQuestlineNode_ContentBase>(Node);
			if (!ContentNode) continue;

			const FPrereqExaminerTree Tree = CollectPrereqExpressionTopology(ContentNode);
			if (Tree.IsEmpty()) continue;

			for (const FPrereqExaminerNode& ExamNode : Tree.Nodes)
			{
				if (ExamNode.Type != EPrereqExaminerNodeType::Leaf) continue;
				if (FQuestTagComposer::IsTagRegisteredInRuntime(ExamNode.LeafTag)) continue;

				const UEdGraphNode* SourceForJump = ExamNode.SourceNode.IsValid() ? ExamNode.SourceNode.Get() : ContentNode;
				const FText Lead = FText::Format(
					NSLOCTEXT("SimpleQuestEditor", "ValidateLeafBrokenLead",
						"[{0}] Prereq leaf on '{1}' references missing fact '{2}':"),
					FText::FromString(Asset->GetName()),
					FText::FromString(ContentNode->GetNodeTitle(ENodeTitleType::ListView).ToString()),
					FText::FromString(ExamNode.LeafTag.IsValid() ? ExamNode.LeafTag.ToString() : TEXT("(unresolvable)")));

				Result.Diagnostics.Emplace(BuildValidationMessage(EMessageSeverity::Warning, Lead, SourceForJump), EMessageSeverity::Warning);
				++Result.WarningCount;
			}
		}
	}

	// Helper: resolve the owning UQuestlineGraph asset name from any emitting node, for the "[<Asset>]" prefix in leads.
	auto AssetNameForNode = [](const UEdGraphNode* Node) -> FString
	{
	    if (!Node || !Node->GetGraph()) return TEXT("<unknown asset>");
	    UObject* Outer = Node->GetGraph();
	    while (Outer && !Outer->IsA<UQuestlineGraph>()) Outer = Outer->GetOuter();
	    const UQuestlineGraph* Asset = Cast<UQuestlineGraph>(Outer);
	    return Asset ? Asset->GetName() : TEXT("<unknown asset>");
	};

	// Post-scan pass 1: Rule Exits whose GroupTag isn't produced by any Rule Entry in the project → Error per Exit.
	// This subsumes both "tag completely unregistered" and "tag still registered but Entry was deleted" cases.
	for (const auto& ExitPair : RuleExitsByTag)
	{
	    if (RuleEntryTags.Contains(ExitPair.Key)) continue;

	    for (const TWeakObjectPtr<const UEdGraphNode>& WeakExit : ExitPair.Value)
	    {
	        const UEdGraphNode* ExitNode = WeakExit.Get();
	        if (!ExitNode) continue;

	        const FText Lead = FText::Format(
	            NSLOCTEXT("SimpleQuestEditor", "ValidateRuleExitOrphanLead",
	                "[{0}] Rule Exit references rule '{1}' - no Rule Entry in the project provides this tag:"),
	            FText::FromString(AssetNameForNode(ExitNode)),
	            FText::FromName(ExitPair.Key));

	        Result.Diagnostics.Emplace(BuildValidationMessage(EMessageSeverity::Error, Lead, ExitNode), EMessageSeverity::Error);
	        ++Result.ErrorCount;
	    }
	}

	// Post-scan pass 2: Rule Entries that nobody references project-wide → Warning per Entry.
	for (const auto& EntryPair : RuleEntryTags)
	{
	    if (RuleExitsByTag.Contains(EntryPair.Key)) continue;

	    const UEdGraphNode* EntryNode = EntryPair.Value.Get();
	    if (!EntryNode) continue;

	    const FText Lead = FText::Format(
	        NSLOCTEXT("SimpleQuestEditor", "ValidateUnusedRuleEntryLead",
	            "[{0}] Rule Entry '{1}' is not referenced by any Rule Exit in the project. Remove it, or use Stale Quest Tags (Window → Developer Tools → Debug) to sweep unused rules alongside other stale references:"),
	        FText::FromString(AssetNameForNode(EntryNode)),
	        FText::FromName(EntryPair.Key));

	    Result.Diagnostics.Emplace(BuildValidationMessage(EMessageSeverity::Warning, Lead, EntryNode), EMessageSeverity::Warning);
	    ++Result.WarningCount;
	}

	UE_LOG(LogSimpleQuestCompiler, Log, TEXT("ValidateProjectPrereqTags: scanned %d asset(s), %d error(s), %d warning(s)"),
		QuestlineAssets.Num(), Result.ErrorCount, Result.WarningCount);

	return Result;
}

namespace
{
	/**
	 * Pure component-list stale-tag scan. Iterates Components and reports EVERY authored tag field a component
	 * carries, emitting one FStaleQuestTagEntry per stale tag found. Source / PackagePath / AssociatedActor are
	 * stamped on every entry; Component pointer is the specific component carrying the stale tag.
	 *
	 * The three checks are INDEPENDENT, not a dispatch. A Giver is also a Trigger and an Observer, so it carries
	 * four authored tag fields and every one of them needs scanning - an else-chain reports only the first and
	 * leaves a stale ObservedTags entry on a Trigger or a Giver invisible.
	 *
	 * Used by both the AActor-based scanner (Tier 1 / loaded-level path, where components come from
	 * Actor->GetComponents) AND the BP-CDO scanner (Tier 2, where components come from the CDO's native
	 * subobjects + the BP's SimpleConstructionScript template nodes + InheritableComponentHandler overrides).
	 */
	void ScanComponentsForStaleTags(
		const TArray<UActorComponent*>& Components,
		AActor* AssociatedActor,
		FSimpleQuestEditorUtilities::EStaleQuestTagSource Source,
		const FString& PackagePath,
		TArray<FSimpleQuestEditorUtilities::FStaleQuestTagEntry>& OutEntries)
	{
		using FStaleQuestTagEntry = FSimpleQuestEditorUtilities::FStaleQuestTagEntry;

		auto EmitIfStale = [&](USimpleCoreObserverComponent* Component, const FString& FieldLabel, const FGameplayTag& Tag)
		{
			// AN EMPTY TAG IS UNSET, NOT STALE. It names nothing, so no rename or deletion left it behind. Nor can it be a stale
			// tag that lost its name on load: since UE 5.5 the engine keeps an unregistered tag's name. Only the ObservedTags map
			// can hold an empty tag (a row added in the Details panel and never given one; the tag containers refuse it), and the
			// runtime skips that row without a word, so the scan does too. IsTagRegisteredInRuntime is false for an empty tag,
			// so without this check a blank row came out of the scan as the stale tag "None".
			if (!Tag.IsValid())
			{
				UE_LOG(LogSimpleQuestCompiler, Verbose,
					TEXT("ScanComponentsForStaleTags: %s on '%s' has an empty %s entry - unset, not stale; skipped (%s)"),
					*GetNameSafe(Component), *GetNameSafe(AssociatedActor), *FieldLabel, *PackagePath);
				return;
			}
			if (FQuestTagComposer::IsTagRegisteredInRuntime(Tag)) return;
			FStaleQuestTagEntry Entry;
			Entry.Actor = AssociatedActor;
			Entry.Component = Component;
			Entry.FieldLabel = FieldLabel;
			Entry.StaleTag = Tag;
			Entry.Source = Source;
			Entry.PackagePath = PackagePath;
			OutEntries.Add(MoveTemp(Entry));
		};

		for (UActorComponent* Comp : Components)
		{
			if (!Comp) continue;

			if (UQuestGiverComponent* Giver = Cast<UQuestGiverComponent>(Comp))
			{
				for (const FGameplayTag& Tag : Giver->GetQuestTagsToGive())
					EmitIfStale(Giver, TEXT("QuestTagsToGive"), Tag);
			}
			if (UQuestTriggerComponent* Trigger = Cast<UQuestTriggerComponent>(Comp))
			{
				for (const FGameplayTag& Tag : Trigger->GetStepTagsToTrigger())
					EmitIfStale(Trigger, TEXT("StepTagsToTrigger"), Tag);
			}
			if (UQuestObserverComponent* Observer = Cast<UQuestObserverComponent>(Comp))
			{
				for (const auto& Pair : Observer->GetObservedTags())
					EmitIfStale(Observer, TEXT("ObservedTags"), Pair.Key);
			}
		}
	}

	/**
	 * Actor Blueprint CDO surface - Tier 2. For each actor-derived UBlueprint asset, gathers components from
	 * three sources and runs the shared ScanComponentsForStaleTags over the merged list:
	 *   1. Native components on the CDO (C++ CreateDefaultSubobject in the constructor chain).
	 *   2. SimpleConstructionScript nodes - components added via this BP's Components panel. These are template
	 *      instances whose property values represent what an actor instance gets at construction time.
	 *   3. InheritableComponentHandler records - overrides this BP applies to components inherited from a parent
	 *      BP. The override-template carries the authored property values used for instances of THIS BP.
	 *
	 * Walking all three is necessary because Actor->GetComponents on a CDO is unreliable for SCS / ICH-sourced
	 * components in the general case (depends on whether the BP has been compiled and the CDO recreated). The
	 * explicit walk catches all three of UQuestGiverComponent / UQuestTriggerComponent / UQuestObserverComponent
	 * regardless of how the designer added them.
	 *
	 * Pre-filters via AR-cached NativeParentClass tag so we don't sync-load non-actor BPs (UMG widget BPs, anim
	 * BPs, etc.). At typical project sizes the bounded sync-load cost is acceptable as a one-shot designer-driven
	 * action; Phase 4's Full Project Scan button wraps the whole pass in an FScopedSlowTask for the UI.
	 */
	void ScanActorBlueprintCDOs(TArray<FSimpleQuestEditorUtilities::FStaleQuestTagEntry>& OutEntries, int32& OutLoadFailures)
	{
		FAssetRegistryModule& ARM = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		IAssetRegistry& AR = ARM.Get();
		if (AR.IsLoadingAssets())
		{
			UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("ScanActorBlueprintCDOs: AssetRegistry still loading; waiting for completion before scan"));
			AR.WaitForCompletion();
		}

		FARFilter Filter;
		Filter.ClassPaths.Add(UBlueprint::StaticClass()->GetClassPathName());
		Filter.bRecursiveClasses = true;
		TArray<FAssetData> BlueprintAssets;
		AR.GetAssets(Filter, BlueprintAssets);

		// Pre-filter to actor-derived BPs via AR-cached NativeParentClass tag - avoids sync-loading UMG / anim /
		// widget blueprints. Tag value is in "Class'/Script/Engine.Actor'" wrapped form; ExportTextPathToObjectPath
		// strips the wrapper. FindObject<UClass> resolves against the in-memory class registry without loading.
		static const FName NativeParentClassTag(TEXT("NativeParentClass"));
		TArray<FAssetData> ActorBlueprints;
		ActorBlueprints.Reserve(BlueprintAssets.Num());
		for (const FAssetData& AssetData : BlueprintAssets)
		{
			FString ParentClassPath;
			if (!AssetData.GetTagValue(NativeParentClassTag, ParentClassPath)) continue;

			const FString ObjectPath = FPackageName::ExportTextPathToObjectPath(ParentClassPath);
			UClass* ParentClass = FindObject<UClass>(nullptr, *ObjectPath);
			if (!ParentClass) continue;
			if (!ParentClass->IsChildOf(AActor::StaticClass())) continue;

			ActorBlueprints.Add(AssetData);
		}

		int32 NumLoadFailed = 0;
		// The message is what makes this visible: the editor's progress dialog shows one nested task beneath its main bar,
		// and only one with a default message that has been open for half a second. The frames below then name each item.
		FScopedSlowTask SlowTask(static_cast<float>(FMath::Max(ActorBlueprints.Num(), 1)),   // never 0: progress divides by it
			NSLOCTEXT("SimpleQuestEditor", "StaleScanBlueprintPass", "Scanning actor Blueprints"));
		for (const FAssetData& BPData : ActorBlueprints)
		{
			SlowTask.EnterProgressFrame(1.f, FText::Format(
				NSLOCTEXT("SimpleQuestEditor", "StaleScanBlueprint", "Checking Blueprint {0}"), FText::FromName(BPData.AssetName)));
			UBlueprint* BP = Cast<UBlueprint>(BPData.GetAsset());  // sync-load
			UBlueprintGeneratedClass* BPGC = BP ? Cast<UBlueprintGeneratedClass>(BP->GeneratedClass) : nullptr;
			if (!BPGC)
			{
				// Counted, not skipped quietly: a Blueprint this scan could not open is one it never checked, and a caller
				// turning the result into a verdict has to know the difference (FStaleTagScanCoverage).
				UE_LOG(LogSimpleQuestCompiler, Warning, TEXT("ScanActorBlueprintCDOs: '%s' %s - not scanned."),
					*BPData.PackageName.ToString(), BP ? TEXT("has no generated class") : TEXT("failed to load"));
				++NumLoadFailed;
				continue;
			}

			AActor* CDOActor = Cast<AActor>(BPGC->GetDefaultObject());

			// Gather components from all three authoring surfaces, AddUnique-deduped (a single component reachable
			// via two paths only gets scanned once).
			TArray<UActorComponent*> Components;
			CollectActorBlueprintComponents(*BPGC, CDOActor, Components);

			if (Components.Num() == 0) continue;

			const FString PackagePath = BPData.PackageName.ToString();
			ScanComponentsForStaleTags(Components, CDOActor,
				FSimpleQuestEditorUtilities::EStaleQuestTagSource::ActorBlueprintCDO,
				PackagePath, OutEntries);
		}

		UE_LOG(LogSimpleQuestCompiler, Display,
			TEXT("ScanActorBlueprintCDOs: scanned %d actor-derived blueprint(s) of %d total blueprint(s) found in AR, %d failed to load"),
			ActorBlueprints.Num() - NumLoadFailed, BlueprintAssets.Num(), NumLoadFailed);
		OutLoadFailures = NumLoadFailed;
	}

	/**
	 * Does this component hold authored quest tags the stale-tag scan can read? The four role components are
	 * siblings now rather than a chain, so there is no single base to test - and testing their shared base would be
	 * wrong in the other direction, because it also matches a component that only watches world state facts.
	 *
	 * Deliberately matches exactly the three types EmitStaleTagsForComponents reads. A filter broader than its
	 * emitter costs sync-loads for nothing; a filter narrower than its emitter silently misses rows. Add a type here
	 * when, and only when, the emitter learns to read it.
	 */
	bool ComponentCanHoldQuestTags(const UActorComponent* Comp)
	{
		return Comp && (Comp->IsA<UQuestObserverComponent>()
			|| Comp->IsA<UQuestTriggerComponent>()
			|| Comp->IsA<UQuestGiverComponent>());
	}

	/**
	 * Predicate: does this BP's component tree (native CDO + SCS templates + ICH overrides) contain at least
	 * one component holding authored quest tags? Cheaper than a full scan because we bail on the first match.
	 */
	bool BlueprintHasAnyQuestComponent(UBlueprint* BP)
	{
		if (!BP) return false;
		UBlueprintGeneratedClass* BPGC = Cast<UBlueprintGeneratedClass>(BP->GeneratedClass);
		if (!BPGC) return false;

		auto AnyQuestComponent = [](const TArray<UActorComponent*>& Components) -> bool
		{
			for (UActorComponent* Comp : Components)
			{
				if (ComponentCanHoldQuestTags(Comp)) return true;
			}
			return false;
		};

		if (AActor* CDOActor = Cast<AActor>(BPGC->GetDefaultObject(false)))
		{
			TArray<UActorComponent*> Components;
			CDOActor->GetComponents(Components);
			if (AnyQuestComponent(Components)) return true;
		}

		if (USimpleConstructionScript* SCS = BPGC->SimpleConstructionScript)
		{
			TArray<UActorComponent*> SCSTemplates;
			for (USCS_Node* Node : SCS->GetAllNodes())
			{
				if (Node && Node->ComponentTemplate) SCSTemplates.Add(Node->ComponentTemplate);
			}
			if (AnyQuestComponent(SCSTemplates)) return true;
		}

		if (UInheritableComponentHandler* ICH = BPGC->GetInheritableComponentHandler())
		{
			TArray<UActorComponent*> ICHTemplates;
			ICH->GetAllTemplates(ICHTemplates);
			if (AnyQuestComponent(ICHTemplates)) return true;
		}

		return false;
	}

	/**
	 * Builds the set of UClass* values representing "actor classes known to author a quest role component
	 * in their default component tree." Used by ScanWorldPartitionActors's class-filter opt-in
	 * (FStaleTagScanScope::bComprehensiveWPScan = false) to skip sync-loading WP actors that can't possibly
	 * carry a quest tag.
	 *
	 * Two-pass build:
	 *   1. Native UClass walk via TObjectIterator - catches AActor descendants with C++-added quest
	 *      components (no BP wrapper required). Cheap; no asset loads.
	 *   2. Actor-derived BP walk via the AR - catches BP-authored quest components. Sync-loads each
	 *      actor BP; same cost model as ScanActorBlueprintCDOs's BP walk.
	 *
	 * Built only when the caller opts into the filter (comprehensive mode skips the build entirely).
	 */
	TSet<UClass*> BuildQuestComponentClassSet()
	{
		TSet<UClass*> Result;

		// Pass 1: native classes
		for (TObjectIterator<UClass> It; It; ++It)
		{
			UClass* Cls = *It;
			if (!Cls || Cls->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated)) continue;
			if (!Cls->IsChildOf(AActor::StaticClass())) continue;

			// Skip BP-generated classes - Pass 2 handles those via the BP iteration which gets the full
			// component tree (SCS + ICH). The CDO-only walk here would miss SCS/ICH-added components.
			if (Cls->ClassGeneratedBy != nullptr) continue;

			AActor* CDO = Cast<AActor>(Cls->GetDefaultObject(false));
			if (!CDO) continue;

			TArray<UActorComponent*> Components;
			CDO->GetComponents(Components);
			for (UActorComponent* Comp : Components)
			{
				if (ComponentCanHoldQuestTags(Comp))
				{
					Result.Add(Cls);
					break;
				}
			}
		}

		// Pass 2: BPs
		FAssetRegistryModule& ARM = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		IAssetRegistry& AR = ARM.Get();
		if (AR.IsLoadingAssets()) AR.WaitForCompletion();

		FARFilter Filter;
		Filter.ClassPaths.Add(UBlueprint::StaticClass()->GetClassPathName());
		Filter.bRecursiveClasses = true;
		TArray<FAssetData> BlueprintAssets;
		AR.GetAssets(Filter, BlueprintAssets);

		static const FName NativeParentClassTag(TEXT("NativeParentClass"));
		for (const FAssetData& AssetData : BlueprintAssets)
		{
			FString ParentClassPath;
			if (!AssetData.GetTagValue(NativeParentClassTag, ParentClassPath)) continue;
			const FString ObjectPath = FPackageName::ExportTextPathToObjectPath(ParentClassPath);
			UClass* ParentClass = FindObject<UClass>(nullptr, *ObjectPath);
			if (!ParentClass || !ParentClass->IsChildOf(AActor::StaticClass())) continue;

			UBlueprint* BP = Cast<UBlueprint>(AssetData.GetAsset());  // sync-load
			if (!BP) continue;

			if (BlueprintHasAnyQuestComponent(BP))
			{
				if (UClass* GenClass = BP->GeneratedClass)
				{
					Result.Add(GenClass);
				}
			}
		}

		UE_LOG(LogSimpleQuestCompiler, Verbose,
			TEXT("BuildQuestComponentClassSet: %d quest-component-bearing classes (native + BP combined)"),
			Result.Num());
		return Result;
	}

	/**
	 * WP-level actor scanner. Iterates every WP actor descriptor via FWorldPartitionHelpers::ForEachActorWithLoading
	 * (load → callback → unload per actor, the same iteration the cooker uses). Optional class filter skips
	 * descriptors whose actor class isn't in the quest-component class set - set to nullptr for comprehensive mode.
	 *
	 * The comprehensive path sync-loads every WP actor; on a 10k-actor WP level this is slow but thorough. The
	 * filtered path resolves the class from the descriptor before loading the actor, skipping most of the cost.
	 */
	void ScanWorldPartitionActors(UWorld* World, const FString& PackagePath,
		const TSet<UClass*>* ClassFilter,
		TArray<FSimpleQuestEditorUtilities::FStaleQuestTagEntry>& OutEntries)
	{
		UWorldPartition* WP = World ? World->GetWorldPartition() : nullptr;
		if (!WP) return;

		int32 NumDescriptors = 0;
		int32 NumScanned = 0;
		int32 NumFilteredByClass = 0;

		FWorldPartitionHelpers::ForEachActorWithLoading(WP,
			[&](const FWorldPartitionActorDescInstance* DescInstance) -> bool
			{
				++NumDescriptors;
				if (!DescInstance) return true;

				if (ClassFilter)
				{
					// Resolve actor class from descriptor without forcing actor load. GetActorNativeClass returns
					// the native ancestor; we want the actual actor class (BP-generated or native). Descriptor
					// stores the class path; LoadClass loads just the UClass metadata, not the actor instance.
					UClass* ActorClass = nullptr;
					if (UClass* NativeClass = DescInstance->GetActorNativeClass())
					{
						ActorClass = NativeClass;
					}
					// Some UE 5.6 descriptor variants expose GetBaseClass / GetActorClass / GetActorClassPath -
					// if NativeClass alone misses BP-generated subclasses, the LoadClass fallback below catches
					// them. (Bridge code; remove the LoadClass branch if NativeClass is already the BP class.)

					bool bMatches = false;
					if (ActorClass)
					{
						for (UClass* AllowedClass : *ClassFilter)
						{
							if (ActorClass->IsChildOf(AllowedClass)) { bMatches = true; break; }
						}
					}
					if (!bMatches)
					{
						++NumFilteredByClass;
						return true;
					}
				}

				if (AActor* Actor = DescInstance->GetActor())
				{
					FSimpleQuestEditorUtilities::ScanActorForStaleTags(Actor, FSimpleQuestEditorUtilities::EStaleQuestTagSource::UnloadedLevelInstance,	PackagePath, OutEntries);
					++NumScanned;
				}
				return true;
			});

		UE_LOG(LogSimpleQuestCompiler, Display,
			TEXT("ScanWorldPartitionActors: %s - %d descriptors, %d scanned, %d filtered by class (filter=%s)"),
			*PackagePath, NumDescriptors, NumScanned, NumFilteredByClass,
			ClassFilter ? TEXT("on") : TEXT("off"));
	}

	/**
	 * Unloaded-level surface - Tier 2. Iterates every UWorld asset in the project via the Asset Registry,
	 * skips any that are currently loaded (those are covered by ScanLoadedLevels - avoid double-counting),
	 * sync-loads each remaining umap, and dispatches by world type:
	 *   - Non-WP world: walks PersistentLevel->Actors and runs each through ScanActorForStaleTags.
	 *   - WP-enabled world: hands off to ScanWorldPartitionActors, which uses
	 *     FWorldPartitionHelpers::ForEachActorWithLoading to iterate the actor descriptor database with
	 *     per-actor load/unload (the cooker's iteration pattern). Optional class-filter set, built lazily
	 *     from BuildQuestComponentClassSet, skips descriptors whose class can't carry a quest component;
	 *     comprehensive mode (Scope.bComprehensiveWPScan = true, default) skips the filter and loads every
	 *     actor.
	 *
	 * Loading semantics: FAssetData::GetAsset sync-loads the umap as an asset (NOT as the editor's current
	 * world - no PIE init, no BeginPlay, no sublevel streaming). For non-WP worlds, persistent-level actor
	 * iteration gives us the design-time actor set authored into the umap. For WP worlds, the descriptor
	 * walk gives us the full external-actor set without needing to load actors that won't be scanned.
	 *
	 * Cleanup: sync-loaded non-WP worlds stay resident until the next GC. Acceptable for a one-shot
	 * designer-driven scan; aggressive unload after the scan would risk corrupting the editor if any
	 * sublevel reference is already held by the editor's main world. WP descriptors handle their own
	 * per-actor unload via FWorldPartitionHelpers, so memory pressure scales with class-filter strictness
	 * rather than total actor count.
	 *
	 * Class-filter gap (only when bComprehensiveWPScan = false): per-instance component additions -
	 * dropping a quest role component onto a single placed actor instance without modifying its BP - won't
	 * pass the filter because the instance's class isn't in the quest-component class set. Comprehensive
	 * mode catches it. Documented as a deliberate trade in FStaleTagScanScope::bComprehensiveWPScan.
	 */
	void ScanUnloadedLevels(const FSimpleQuestEditorUtilities::FStaleTagScanScope& Scope, TArray<FSimpleQuestEditorUtilities::FStaleQuestTagEntry>& OutEntries, int32& OutLoadFailures)
	{
		FAssetRegistryModule& ARM = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		IAssetRegistry& AR = ARM.Get();
		if (AR.IsLoadingAssets())
		{
			UE_LOG(LogSimpleQuestCompiler, Verbose, TEXT("ScanUnloadedLevels: AssetRegistry still loading; waiting for completion before scan"));
			AR.WaitForCompletion();
		}

		// Build class filter set lazily - only when the user opted out of comprehensive WP mode AND we'll
		// actually encounter a WP level. Cheaper to defer than to build unconditionally.
		TOptional<TSet<UClass*>> ClassFilter;
		auto EnsureClassFilter = [&]() -> const TSet<UClass*>*
		{
			if (Scope.bComprehensiveWPScan) return nullptr;
			if (!ClassFilter.IsSet()) ClassFilter = BuildQuestComponentClassSet();
			return &ClassFilter.GetValue();
		};

		// Build a snapshot of editor-active world packages - these are Tier 1's territory and should not be
		// re-scanned here. Note we deliberately do NOT use FindPackage as the skip predicate: a world that
		// was sync-loaded by a previous ScanUnloadedLevels call stays resident in memory (per the documented
		// "stays resident until GC" behavior) and FindPackage would return non-null for it on subsequent
		// scans - but that world is NOT an active editor world, so Tier 1 wouldn't pick it up either. Using
		// GetWorldContexts ensures we only skip worlds Tier 1 actually covers; everything else gets scanned,
		// regardless of whether it happens to already be in memory.
		TSet<FName> EditorWorldPackages;
		if (GEditor)
		{
			for (const FWorldContext& Context : GEditor->GetWorldContexts())
			{
				if (Context.WorldType != EWorldType::Editor) continue;
				UWorld* ActiveWorld = Context.World();
				if (!ActiveWorld) continue;
				if (UPackage* Pkg = ActiveWorld->GetOutermost())
				{
					EditorWorldPackages.Add(Pkg->GetFName());
				}
			}
		}

		FARFilter Filter;
		Filter.ClassPaths.Add(UWorld::StaticClass()->GetClassPathName());
		Filter.bRecursiveClasses = false;
		TArray<FAssetData> WorldAssets;
		AR.GetAssets(Filter, WorldAssets);

		int32 NumAlreadyLoaded = 0;
		int32 NumNonWPScanned = 0;
		int32 NumWPScanned = 0;
		int32 NumLoadFailed = 0;

		// Has a message so the progress dialog shows it - see ScanActorBlueprintCDOs.
		FScopedSlowTask SlowTask(static_cast<float>(FMath::Max(WorldAssets.Num(), 1)),   // never 0: progress divides by it
			NSLOCTEXT("SimpleQuestEditor", "StaleScanUnloadedPass", "Scanning unloaded levels"));
		for (const FAssetData& WorldData : WorldAssets)
		{
			SlowTask.EnterProgressFrame(1.f, FText::Format(
				NSLOCTEXT("SimpleQuestEditor", "StaleScanLevel", "Checking level {0}"), FText::FromName(WorldData.AssetName)));
			const FString PackagePath = WorldData.PackageName.ToString();

			if (EditorWorldPackages.Contains(WorldData.PackageName))
			{
				++NumAlreadyLoaded;
				continue;
			}

			// Either truly unloaded, OR in memory from a prior ScanUnloadedLevels run. Either way we want to
			// scan it now - reuse the already-resident world if possible to skip a redundant sync-load.
			UWorld* World = nullptr;
			if (UPackage* ExistingPkg = FindPackage(nullptr, *PackagePath))
			{
				World = UWorld::FindWorldInPackage(ExistingPkg);
			}
			if (!World)
			{
				World = Cast<UWorld>(WorldData.GetAsset());  // sync-load
			}
			if (!World)
			{
				// Counted, not skipped quietly: a level this scan could not open is one it never checked, and a caller turning
				// the result into a verdict has to know the difference (FStaleTagScanCoverage).
				UE_LOG(LogSimpleQuestCompiler, Warning, TEXT("ScanUnloadedLevels: '%s' failed to load - not scanned."), *PackagePath);
				++NumLoadFailed;
				continue;
			}

			if (World->IsPartitionedWorld() && World->GetWorldPartition())
			{
				// Sync-loading a UWorld asset via FAssetData::GetAsset doesn't initialize the world or populate
				// its WP actor descriptor container - those happen during the editor's Map_Load pipeline, which
				// we're not on. Without init, FWorldPartitionHelpers::ForEachActorWithLoading walks an empty
				// container and finds nothing.
				//
				// Lifecycle is messier than just InitWorld: in commandlet mode the helper's per-batch and
				// end-of-iteration GC passes use RF_NoFlags as KeepFlags (WorldPartitionHelpers.cpp:268) - only
				// root-set objects survive. Our sync-loaded World has no rooted referencer, so it goes
				// unreachable mid-scan; UWorldPartition::BeginDestroy / UTickableWorldSubsystem::BeginDestroy
				// then assert because the WP and its tickable subsystems are still initialized.
				//
				// FScopedEditorWorld is the engine's blessed RAII helper for this exact case (used by the WP
				// convert commandlet, etc.). It handles: AddToRoot, GWorld + EditorWorldContext swap, InitWorld,
				// UpdateModelComponents, UpdateWorldComponents, UpdateLevelStreaming on construction; and
				// DestroyWorld (which routes through CleanupWorld + subsystem deinit + WP Uninitialize) +
				// RemoveFromRoot + GWorld restore on destruction. We init as Editor type and disable all
				// play-mode subsystems - we just want WP iteration, no physics / nav / AI / audio overhead.
				if (!World->bIsWorldInitialized)
				{
					FScopedEditorWorld ScopedWorld(World, UWorld::InitializationValues()
						.ShouldSimulatePhysics(false)
						.EnableTraceCollision(false)
						.CreateNavigation(false)
						.CreateAISystem(false)
						.AllowAudioPlayback(false)
						.CreatePhysicsScene(false), EWorldType::Editor);

					ScanWorldPartitionActors(World, PackagePath, EnsureClassFilter(), OutEntries);
				}
				else
				{
					// Already-initialized (resident from a prior run still pending GC, or some external owner
					// holds it). Scan directly without taking ownership of the lifecycle - FScopedEditorWorld
					// asserts on already-initialized worlds and would interfere with the real owner anyway.
					UE_LOG(LogSimpleQuestCompiler, Verbose,
						TEXT("ScanUnloadedLevels: '%s' already initialized; scanning without lifecycle wrapper"),
						*PackagePath);
					ScanWorldPartitionActors(World, PackagePath, EnsureClassFilter(), OutEntries);
				}
				++NumWPScanned;
			}
			else if (ULevel* PersistentLevel = World->PersistentLevel)
			{
				int32 NumActorsInLevel = 0;
				for (AActor* Actor : PersistentLevel->Actors)
				{
					if (!Actor) continue;
					FSimpleQuestEditorUtilities::ScanActorForStaleTags(Actor, FSimpleQuestEditorUtilities::EStaleQuestTagSource::UnloadedLevelInstance,	PackagePath, OutEntries);
					++NumActorsInLevel;
				}
				UE_LOG(LogSimpleQuestCompiler, Display,
					TEXT("ScanUnloadedLevels: non-WP world '%s' - %d actors walked"),
					*PackagePath, NumActorsInLevel);
				++NumNonWPScanned;
			}
		}

		UE_LOG(LogSimpleQuestCompiler, Display,
			TEXT("ScanUnloadedLevels: %d total worlds in AR; %d already loaded (Tier 1), %d non-WP scanned, %d WP scanned (mode=%s), %d load failures"),
			WorldAssets.Num(), NumAlreadyLoaded, NumNonWPScanned, NumWPScanned,
			Scope.bComprehensiveWPScan ? TEXT("comprehensive") : TEXT("class-filtered"),
			NumLoadFailed);
		OutLoadFailures = NumLoadFailed;
	}

	/**
	 * Loaded-level surface - Tier 1 baseline. Walks GEditor->GetWorldContexts and scans every actor in every
	 * editor-type world. Carries the world's package path on each entry for consistency with the Tier 2 surfaces
	 * (the panel doesn't currently use it for loaded entries since the actor pointer is enough, but the field
	 * is populated for the commandlet's structured output).
	 */
	void ScanLoadedLevels(TArray<FSimpleQuestEditorUtilities::FStaleQuestTagEntry>& OutEntries)
	{
		if (!GEditor) return;

		for (const FWorldContext& Context : GEditor->GetWorldContexts())
		{
			UWorld* World = Context.World();
			if (!World || Context.WorldType != EWorldType::Editor) continue;

			const FString WorldPackagePath = World->GetOutermost() ? World->GetOutermost()->GetName() : FString();

			for (TActorIterator<AActor> It(World); It; ++It)
			{
				FSimpleQuestEditorUtilities::ScanActorForStaleTags(*It, FSimpleQuestEditorUtilities::EStaleQuestTagSource::LoadedLevelInstance, WorldPackagePath, OutEntries);
			}
		}
	}
}

TArray<FSimpleQuestEditorUtilities::FStaleQuestTagEntry> FSimpleQuestEditorUtilities::CollectStaleQuestTagEntries(FStaleTagScanScope Scope, FStaleTagScanCoverage* OutCoverage)
{
	TArray<FStaleQuestTagEntry> Result;
	FStaleTagScanCoverage Coverage;

	// One frame per pass, so a progress dialog the caller opened (the panel's Full Project Scan) moves as the passes run;
	// each pass then advances per Blueprint or per level inside its frame. Without a dialog - Scan Loaded, the commandlet -
	// this is bookkeeping only. The weights are a rough estimate of each pass's cost, not a measurement: the two sync-loading
	// passes dominate, and unloaded levels most of all. No messages here: the dialog has room for one nested line, and the
	// passes' own tasks fill it with the item being checked, which names the pass anyway.
	const float LoadedWork    = Scope.bLoadedLevels ? 1.f : 0.f;
	const float BlueprintWork = Scope.bActorBlueprintCDOs ? 3.f : 0.f;
	const float UnloadedWork  = Scope.bUnloadedLevels ? 6.f : 0.f;
	FScopedSlowTask SlowTask(FMath::Max(LoadedWork + BlueprintWork + UnloadedWork, 1.f));

	if (Scope.bLoadedLevels)
	{
		SlowTask.EnterProgressFrame(LoadedWork);
		ScanLoadedLevels(Result);
	}
	if (Scope.bActorBlueprintCDOs)
	{
		SlowTask.EnterProgressFrame(BlueprintWork);
		ScanActorBlueprintCDOs(Result, Coverage.BlueprintLoadFailures);
	}
	if (Scope.bUnloadedLevels)
	{
		SlowTask.EnterProgressFrame(UnloadedWork);
		ScanUnloadedLevels(Scope, Result, Coverage.WorldLoadFailures);
	}

	UE_LOG(LogSimpleQuestCompiler, Display,
		TEXT("CollectStaleQuestTagEntries: %d stale reference(s) found (scope flags: loaded=%s, bpCDOs=%s, unloaded=%s; ")
		TEXT("failed to load: %d world(s), %d blueprint(s))"),
		Result.Num(),
		Scope.bLoadedLevels ? TEXT("on") : TEXT("off"),
		Scope.bActorBlueprintCDOs ? TEXT("on") : TEXT("off"),
		Scope.bUnloadedLevels ? TEXT("on") : TEXT("off"),
		Coverage.WorldLoadFailures, Coverage.BlueprintLoadFailures);

	if (OutCoverage)
	{
		*OutCoverage = Coverage;
	}
	return Result;
}

void FSimpleQuestEditorUtilities::ScanActorForStaleTags(AActor* Actor, EStaleQuestTagSource Source, const FString& PackagePath, TArray<FStaleQuestTagEntry>& OutEntries)
{
	if (!Actor) return;
	TArray<UActorComponent*> Components;
	Actor->GetComponents(Components);
	ScanComponentsForStaleTags(Components, Actor, Source, PackagePath, OutEntries);
}

